// SPDX-License-Identifier: MIT
#include "nav_city.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <queue>

namespace npc {

namespace {

constexpr float kDefaultHalfExtentFt = 120.0f;
constexpr float kDomainAltBandFt = 24.0f;

float densityMultiplier(Density d) {
    switch (d) {
        case Density::Low:     return 0.55f;
        case Density::Medium:  return 1.00f;
        case Density::High:    return 1.45f;
        case Density::Crowded: return 1.85f;
    }
    return 1.0f;
}

void transformPoint3x4(const float m[12], float x, float y, float z, float out[3]) {
    out[0] = m[0] * x + m[1] * y + m[2] * z + m[3];
    out[1] = m[4] * x + m[5] * y + m[6] * z + m[7];
    out[2] = m[8] * x + m[9] * y + m[10] * z + m[11];
}

void boundedCityBuildings(std::vector<OsmBuildingInfo>& out) {
    out.clear();
    const uint32_t reported = osm_city_buildings(nullptr, sizeof(OsmBuildingInfo), 0);
    const uint32_t count = std::min<uint32_t>(reported, CityNav::kMaxBuildings);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_city_buildings(out.data(), sizeof(OsmBuildingInfo), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedWorldRoads(std::vector<OsmRoadSegment>& out) {
    out.clear();
    const uint32_t reported = osm_world_roads(nullptr, sizeof(OsmRoadSegment), 0);
    const uint32_t count = std::min<uint32_t>(reported, CityNav::kMaxRoads);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_world_roads(out.data(), sizeof(OsmRoadSegment), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedCityFences(std::vector<OsmFenceSegment>& out) {
    out.clear();
    const uint32_t reported = osm_city_fences(nullptr, sizeof(OsmFenceSegment), 0);
    const uint32_t count = std::min<uint32_t>(reported, CityNav::kMaxFences);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_city_fences(out.data(), sizeof(OsmFenceSegment), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedBuildingWalkRooms(OsmBuilding b, std::vector<OsmWalkRoom>& out) {
    out.clear();
    if (!b) return;
    const uint32_t reported = osm_building_walk_rooms(b, nullptr, sizeof(OsmWalkRoom), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxRooms);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_building_walk_rooms(b, out.data(), sizeof(OsmWalkRoom), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedBuildingWalkEdges(OsmBuilding b, std::vector<OsmWalkEdge>& out) {
    out.clear();
    if (!b) return;
    const uint32_t reported = osm_building_walk_edges(b, nullptr, sizeof(OsmWalkEdge), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxEdges);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_building_walk_edges(b, out.data(), sizeof(OsmWalkEdge), count);
    out.resize(std::min<uint32_t>(got, count));
}

void boundedBuildingWalkSpots(OsmBuilding b, std::vector<OsmWalkSpot>& out) {
    out.clear();
    if (!b) return;
    const uint32_t reported = osm_building_walk_spots(b, nullptr, sizeof(OsmWalkSpot), 0);
    const uint32_t count = std::min<uint32_t>(reported, ShipNav::kMaxSpots);
    if (count == 0) return;
    out.resize(count);
    const uint32_t got = osm_building_walk_spots(b, out.data(), sizeof(OsmWalkSpot), count);
    out.resize(std::min<uint32_t>(got, count));
}

float cellCost(uint8_t kind) {
    switch (kind) {
        case kCellRoadShoulder: return 0.55f;
        case kCellYard:         return 0.85f;
        case kCellEntrance:     return 0.80f;
        default:                return 1.00f;
    }
}

} // namespace

// ---------------------------------------------------------------- Domain helpers

NavDomainKey NavDomainKey::fromBuilding(const OsmBuildingInfo& b) {
    if (b.is_undersea != 0u) return NavDomainKey::undersea(b.platform_id);
    if (b.enclosure_id != 0u) return NavDomainKey::enclosure(b.enclosure_id, b.platform_id);
    if (b.platform_id != 0u) return NavDomainKey::platform(b.platform_id);
    return NavDomainKey::terrain();
}

int32_t DomainGrid::worldToGridX(float x) const {
    return static_cast<int32_t>(std::floor((x - origin_x) / cell_size));
}

int32_t DomainGrid::worldToGridY(float y) const {
    return static_cast<int32_t>(std::floor((y - origin_y) / cell_size));
}

bool DomainGrid::isBlocked(uint8_t kind) {
    return kind == kCellBuildingHull || kind == kCellFence ||
           kind == kCellWater || kind == kCellCliff || kind == kCellDomeWall;
}

void CityNav::transformBoxXY(const OsmBuildingInfo& b, const float bmin[3], const float bmax[3],
                             float out_min_xy[2], float out_max_xy[2]) {
    float p[3];
    out_min_xy[0] = out_min_xy[1] = 1.0e30f;
    out_max_xy[0] = out_max_xy[1] = -1.0e30f;
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            const float lx = ix ? bmax[0] : bmin[0];
            const float ly = iy ? bmax[1] : bmin[1];
            transformPoint3x4(b.transform, lx, ly, bmin[2], p);
            out_min_xy[0] = std::min(out_min_xy[0], p[0]);
            out_min_xy[1] = std::min(out_min_xy[1], p[1]);
            out_max_xy[0] = std::max(out_max_xy[0], p[0]);
            out_max_xy[1] = std::max(out_max_xy[1], p[1]);
        }
    }
}

int32_t CityNav::ensureDomain(const NavDomainKey& key, float ref_alt_msl) {
    const auto it = m_domainIndex.find(key);
    if (it != m_domainIndex.end()) return static_cast<int32_t>(it->second);
    const uint32_t idx = static_cast<uint32_t>(m_domains.size());
    DomainGrid g;
    g.key = key;
    g.ref_alt_msl = ref_alt_msl;
    m_domains.push_back(std::move(g));
    m_domainIndex[key] = idx;
    return static_cast<int32_t>(idx);
}

void CityNav::rasterizeSegment(DomainGrid& grid, float x0, float y0, float x1, float y1,
                               uint8_t kind, float half_width_ft, bool supercover) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    const int steps = std::max(1, static_cast<int>(std::ceil(len / (grid.cell_size * 0.4f))));
    const int rad = std::max(0, static_cast<int>(std::ceil(half_width_ft / grid.cell_size)));

    int32_t prev_gx = -999999, prev_gy = -999999;
    for (int s = 0; s <= steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(steps);
        const float wx = x0 + dx * t;
        const float wy = y0 + dy * t;
        const int32_t gx = grid.worldToGridX(wx);
        const int32_t gy = grid.worldToGridY(wy);

        auto paintCell = [&](int32_t cx, int32_t cy) {
            if (!grid.inBounds(cx, cy)) return;
            uint8_t& c = grid.cells[static_cast<size_t>(cy * grid.width + cx)];
            if (kind == kCellFence || kind == kCellDomeWall) {
                c = kind;
            } else if (kind == kCellRoadShoulder && c == kCellOpen) {
                c = kCellRoadShoulder;
            } else if (kind == kCellRoadShoulder && c == kCellYard) {
                c = kCellRoadShoulder;
            }
        };

        if (supercover && prev_gx != -999999 && gx != prev_gx && gy != prev_gy) {
            paintCell(gx, prev_gy);
            paintCell(prev_gx, gy);
        }
        for (int oy = -rad; oy <= rad; ++oy) {
            for (int ox = -rad; ox <= rad; ++ox) {
                paintCell(gx + ox, gy + oy);
            }
        }
        prev_gx = gx;
        prev_gy = gy;
    }
}

void CityNav::buildDomainGrid(DomainGrid& grid,
                              const std::vector<OsmRoadSegment>& roads,
                              const std::vector<OsmFenceSegment>& fences,
                              float focus_x, float focus_y) {
    float min_x = focus_x - kDefaultHalfExtentFt;
    float max_x = focus_x + kDefaultHalfExtentFt;
    float min_y = focus_y - kDefaultHalfExtentFt;
    float max_y = focus_y + kDefaultHalfExtentFt;

    bool has_ref_alt = false;
    float alt_sum = 0.0f;
    uint32_t alt_cnt = 0;

    for (uint32_t bi : grid.building_indices) {
        const CityBuildingState& bs = m_buildings[bi];
        // Clamp local building bounds so distant buildings never drag the grid away from focus.
        const float bmin_x = std::max(focus_x - 240.0f, bs.site_min_xy[0] - 24.0f);
        const float bmax_x = std::min(focus_x + 240.0f, bs.site_max_xy[0] + 24.0f);
        const float bmin_y = std::max(focus_y - 240.0f, bs.site_min_xy[1] - 24.0f);
        const float bmax_y = std::min(focus_y + 240.0f, bs.site_max_xy[1] + 24.0f);
        if (bmax_x > bmin_x && bmax_y > bmin_y) {
            min_x = std::min(min_x, bmin_x);
            min_y = std::min(min_y, bmin_y);
            max_x = std::max(max_x, bmax_x);
            max_y = std::max(max_y, bmax_y);
        }
        alt_sum += bs.info.transform[11];
        ++alt_cnt;
        has_ref_alt = true;
    }
    if (has_ref_alt && alt_cnt > 0) {
        grid.ref_alt_msl = alt_sum / static_cast<float>(alt_cnt);
    }

    const float span_x = std::min(512.0f, std::max(96.0f, max_x - min_x));
    const float span_y = std::min(512.0f, std::max(96.0f, max_y - min_y));
    float cx = 0.5f * (min_x + max_x);
    float cy = 0.5f * (min_y + max_y);
    // Guarantee (focus_x, focus_y) stays well inside the local window.
    cx = std::max(focus_x - 0.25f * span_x, std::min(focus_x + 0.25f * span_x, cx));
    cy = std::max(focus_y - 0.25f * span_y, std::min(focus_y + 0.25f * span_y, cy));

    grid.cell_size = (std::max(span_x, span_y) <= 320.0f) ? 6.0f : 8.0f;
    grid.width = std::min(kMaxGridDim, std::max(16, static_cast<int32_t>(std::ceil(span_x / grid.cell_size))));
    grid.height = std::min(kMaxGridDim, std::max(16, static_cast<int32_t>(std::ceil(span_y / grid.cell_size))));
    grid.origin_x = cx - 0.5f * static_cast<float>(grid.width) * grid.cell_size;
    grid.origin_y = cy - 0.5f * static_cast<float>(grid.height) * grid.cell_size;

    const size_t total = static_cast<size_t>(grid.width * grid.height);
    grid.cells.assign(total, kCellOpen);
    grid.heights.assign(total, grid.ref_alt_msl);
    grid.has_roads = false;

    // Sample Z-aware surface heights, water, and platform deck limits.
    const uint32_t plat_hint = grid.key.platform_id;
    for (int32_t gy = 0; gy < grid.height; ++gy) {
        for (int32_t gx = 0; gx < grid.width; ++gx) {
            const float wx = grid.gridToWorldX(gx);
            const float wy = grid.gridToWorldY(gy);
            const float probe[3] = { wx, wy, grid.ref_alt_msl };
            OsmSurfaceSample ss = {};
            if (!osm_world_surface_sample(probe, grid.ref_alt_msl, plat_hint, &ss) || !ss.has_surface) {
                continue;
            }
            const size_t idx = static_cast<size_t>(gy * grid.width + gx);
            if (grid.key.kind == DomainKind::Platform) {
                if (ss.platform_id != grid.key.platform_id || ss.surface_kind == OSM_SURFACE_SEA_FLOOR) {
                    // Outside platform deck or erroneously hitting seafloor beneath a sea platform.
                    grid.cells[idx] = kCellWater;
                    grid.heights[idx] = grid.ref_alt_msl;
                    continue;
                }
            } else if (grid.key.kind == DomainKind::Undersea) {
                if (ss.surface_kind != OSM_SURFACE_SEA_FLOOR && ss.alt_msl > -1.0f) {
                    grid.cells[idx] = kCellWater;
                    continue;
                }
            } else if (grid.key.kind == DomainKind::Terrain) {
                if (ss.sea_depth_ft > 0.5f &&
                    ss.surface_kind != OSM_SURFACE_BRIDGE &&
                    ss.surface_kind != OSM_SURFACE_PLATFORM) {
                    grid.cells[idx] = kCellWater;
                    grid.heights[idx] = ss.surface_xyz[2];
                    continue;
                }
            }
            grid.heights[idx] = ss.surface_xyz[2];
        }
    }

    // Mark steep cliffs (> kMaxStepFt per cell).
    for (int32_t gy = 0; gy < grid.height; ++gy) {
        for (int32_t gx = 0; gx < grid.width; ++gx) {
            const size_t idx = static_cast<size_t>(gy * grid.width + gx);
            if (DomainGrid::isBlocked(grid.cells[idx])) continue;
            const float h0 = grid.heights[idx];
            if (gx + 1 < grid.width) {
                const float h1 = grid.heights[idx + 1];
                if (std::fabs(h1 - h0) > kMaxStepFt) {
                    grid.cells[idx + 1] = kCellCliff;
                }
            }
            if (gy + 1 < grid.height) {
                const float h1 = grid.heights[idx + static_cast<size_t>(grid.width)];
                if (std::fabs(h1 - h0) > kMaxStepFt) {
                    grid.cells[idx + static_cast<size_t>(grid.width)] = kCellCliff;
                }
            }
        }
    }

    // Mark Part_Site yards / Part_BuildZone decks (enables roadless city & platform routing!).
    for (uint32_t bi : grid.building_indices) {
        const CityBuildingState& bs = m_buildings[bi];
        const int32_t gx0 = std::max(0, grid.worldToGridX(bs.site_min_xy[0]));
        const int32_t gx1 = std::min(grid.width - 1, grid.worldToGridX(bs.site_max_xy[0]));
        const int32_t gy0 = std::max(0, grid.worldToGridY(bs.site_min_xy[1]));
        const int32_t gy1 = std::min(grid.height - 1, grid.worldToGridY(bs.site_max_xy[1]));
        for (int32_t gy = gy0; gy <= gy1; ++gy) {
            for (int32_t gx = gx0; gx <= gx1; ++gx) {
                uint8_t& c = grid.cells[static_cast<size_t>(gy * grid.width + gx)];
                if (c == kCellOpen) c = kCellYard;
            }
        }
    }

    // Rasterize osm_world_roads shoulders ONLY inside matching vertical band & non-enclosed domain.
    if (grid.key.kind != DomainKind::Enclosure) {
        for (const auto& r : roads) {
            const float rz = 0.5f * (r.start_xyz[2] + r.end_xyz[2]);
            if (std::fabs(rz - grid.ref_alt_msl) > kDomainAltBandFt) continue;
            if (grid.key.kind == DomainKind::Undersea && rz > -5.0f) continue;
            if (grid.key.kind == DomainKind::Platform && r.flags == 0u &&
                (std::fabs(r.start_xyz[2] - grid.ref_alt_msl) > 8.0f ||
                 std::fabs(r.end_xyz[2] - grid.ref_alt_msl) > 8.0f)) {
                continue;
            }
            const float hw = std::max(4.0f, 0.5f * r.width_ft);
            rasterizeSegment(grid, r.start_xyz[0], r.start_xyz[1],
                             r.end_xyz[0], r.end_xyz[1],
                             kCellRoadShoulder, hw, false);
            grid.has_roads = true;
        }
    }

    // Block solid OsmFenceSegment lines (1-cell watertight supercover) strictly within matching
    // (platform_id, enclosure_id) BEFORE entrance aprons so entrances are never overwritten.
    for (const auto& f : fences) {
        if (f.platform_id != grid.key.platform_id || f.enclosure_id != grid.key.enclosure_id) continue;
        const float fz = 0.5f * (f.start_xyz[2] + f.end_xyz[2]);
        if (std::fabs(fz - grid.ref_alt_msl) > kDomainAltBandFt) continue;
        rasterizeSegment(grid, f.start_xyz[0], f.start_xyz[1],
                         f.end_xyz[0], f.end_xyz[1],
                         kCellFence, 0.0f, true);
    }

    // Block solid building hulls (building-local hull_min/max transformed to planet-local),
    // then mark entrance aprons walkable.
    for (uint32_t bi : grid.building_indices) {
        const CityBuildingState& bs = m_buildings[bi];
        const int32_t gx0 = std::max(0, grid.worldToGridX(bs.bbox_min_xy[0]));
        const int32_t gx1 = std::min(grid.width - 1, grid.worldToGridX(bs.bbox_max_xy[0]));
        const int32_t gy0 = std::max(0, grid.worldToGridY(bs.bbox_min_xy[1]));
        const int32_t gy1 = std::min(grid.height - 1, grid.worldToGridY(bs.bbox_max_xy[1]));
        for (int32_t gy = gy0; gy <= gy1; ++gy) {
            for (int32_t gx = gx0; gx <= gx1; ++gx) {
                grid.cells[static_cast<size_t>(gy * grid.width + gx)] = kCellBuildingHull;
            }
        }
        // Keep real (or provisional) entrance apron walkable.
        const int32_t ex = grid.worldToGridX(bs.entrance_xyz[0]);
        const int32_t ey = grid.worldToGridY(bs.entrance_xyz[1]);
        if (grid.inBounds(ex, ey)) {
            grid.cells[static_cast<size_t>(ey * grid.width + ex)] = kCellEntrance;
        }
    }
}

void CityNav::refreshWorld(float focus_x, float focus_y, float focus_z, bool force) {
    OsmCityInfo info = {};
    if (osm_city_info(&info)) {
        m_cityInfo = info;
    } else {
        m_cityInfo = {};
    }

    std::vector<OsmBuildingInfo> raw_buildings;
    std::vector<OsmRoadSegment> raw_roads;
    std::vector<OsmFenceSegment> raw_fences;
    boundedCityBuildings(raw_buildings);
    boundedWorldRoads(raw_roads);
    boundedCityFences(raw_fences);

    // Lightweight signature to skip redundant full rebuilds when focus & inputs are unchanged.
    uint64_t sig = 14695981039346656037ull;
    auto mix = [&](uint64_t v) {
        sig ^= v;
        sig *= 1099511628211ull;
    };
    mix(m_cityInfo.settlement_kind);
    mix(m_cityInfo.capitol_id);
    mix(m_cityInfo.wx_condition);
    mix(m_cityInfo.hazard_kind);
    mix(raw_buildings.size());
    mix(raw_roads.size());
    mix(raw_fences.size());
    for (const auto& b : raw_buildings) {
        mix(b.handle);
        mix(b.design_loaded);
        mix(b.entrance_count);
    }
    const float fdx = focus_x - m_lastFocus[0];
    const float fdy = focus_y - m_lastFocus[1];
    const float fdz = focus_z - m_lastFocus[2];
    if (!force && m_hasBuilt && sig == m_lastSignature &&
        (fdx * fdx + fdy * fdy + fdz * fdz) < (kRebuildMoveThresholdFt * kRebuildMoveThresholdFt)) {
        return;
    }
    m_hasBuilt = true;
    m_lastFocus[0] = focus_x; m_lastFocus[1] = focus_y; m_lastFocus[2] = focus_z;
    m_lastSignature = sig;
    ++m_rebuildCount;

    // Progressive AuBdReport -> design_loaded == 1 refinement.
    std::unordered_map<OsmBuilding, CityBuildingState> prev;
    for (auto& bs : m_buildings) {
        prev.emplace(bs.info.handle, std::move(bs));
    }

    m_buildings.clear();
    m_buildingIndex.clear();
    m_domains.clear();
    m_domainIndex.clear();
    m_links.clear();

    // Always create the local Terrain domain around focus point (unless solely undersea).
    ensureDomain(NavDomainKey::terrain(), focus_z);

    m_buildings.reserve(raw_buildings.size());
    for (const auto& b : raw_buildings) {
        CityBuildingState bs;
        auto pit = prev.find(b.handle);
        const bool was_refined = (pit != prev.end() && pit->second.refined);

        bs.info = b;
        bs.domain = NavDomainKey::fromBuilding(b);

        const bool has_hull = (b.hull_max[0] > b.hull_min[0] + 0.1f) &&
                              (b.hull_max[1] > b.hull_min[1] + 0.1f);
        const float* hmin = has_hull ? b.hull_min : b.site_min;
        const float* hmax = has_hull ? b.hull_max : b.site_max;
        transformBoxXY(b, hmin, hmax, bs.bbox_min_xy, bs.bbox_max_xy);

        const bool has_site = (b.site_max[0] > b.site_min[0] + 0.1f) &&
                              (b.site_max[1] > b.site_min[1] + 0.1f);
        if (has_site) {
            transformBoxXY(b, b.site_min, b.site_max, bs.site_min_xy, bs.site_max_xy);
        } else {
            bs.site_min_xy[0] = bs.bbox_min_xy[0] - 8.0f;
            bs.site_min_xy[1] = bs.bbox_min_xy[1] - 8.0f;
            bs.site_max_xy[0] = bs.bbox_max_xy[0] + 8.0f;
            bs.site_max_xy[1] = bs.bbox_max_xy[1] + 8.0f;
        }

        if (b.design_loaded != 0u) {
            if (b.entrance_count > 0u) {
                std::memcpy(bs.entrance_xyz, b.entrances[0], sizeof(bs.entrance_xyz));
            } else {
                bs.entrance_xyz[0] = 0.5f * (bs.bbox_min_xy[0] + bs.bbox_max_xy[0]);
                bs.entrance_xyz[1] = bs.bbox_min_xy[1] - 2.0f;
                bs.entrance_xyz[2] = b.transform[11];
            }
            if (!was_refined) {
                std::vector<OsmWalkRoom> b_rooms;
                std::vector<OsmWalkEdge> b_edges;
                std::vector<OsmWalkSpot> b_spots;
                boundedBuildingWalkRooms(b.handle, b_rooms);
                boundedBuildingWalkEdges(b.handle, b_edges);
                boundedBuildingWalkSpots(b.handle, b_spots);
                bs.interior = ShipNav::buildFromRaw(b.handle, 0, b_rooms, b_edges, b_spots, {});
            } else {
                bs.interior = std::move(pit->second.interior);
            }
            bs.refined = true;
        } else {
            // Provisional exterior footprint door while design streams in asynchronously.
            bs.entrance_xyz[0] = 0.5f * (bs.bbox_min_xy[0] + bs.bbox_max_xy[0]);
            bs.entrance_xyz[1] = bs.bbox_min_xy[1] - 2.0f;
            bs.entrance_xyz[2] = b.transform[11];
            bs.refined = false;
        }

        const uint32_t b_idx = static_cast<uint32_t>(m_buildings.size());
        m_buildingIndex[b.handle] = b_idx;
        // Only register buildings within the local window into domain grids so distant
        // structures (e.g. x = +2000 ft) never pull the player's local grid off-center.
        const bool in_local_window =
            bs.site_max_xy[0] >= focus_x - kLocalBuildingRadiusFt &&
            bs.site_min_xy[0] <= focus_x + kLocalBuildingRadiusFt &&
            bs.site_max_xy[1] >= focus_y - kLocalBuildingRadiusFt &&
            bs.site_min_xy[1] <= focus_y + kLocalBuildingRadiusFt;
        if (in_local_window) {
            const int32_t d_idx = ensureDomain(bs.domain, b.transform[11]);
            m_domains[static_cast<size_t>(d_idx)].building_indices.push_back(b_idx);
        }
        m_buildings.push_back(std::move(bs));
    }

    for (auto& grid : m_domains) {
        buildDomainGrid(grid, raw_roads, raw_fences, focus_x, focus_y);
    }

    // Explicit cross-domain links ONLY for bridge/ramp/tunnel road segments (flags != 0)
    // choosing the closest walkable altitude match (and matching platform_id from surface sample).
    auto matchEndpointDomain = [&](const float pt[3]) -> int32_t {
        OsmSurfaceSample ss = {};
        const bool has_ss = (osm_world_surface_sample(pt, pt[2], 0u, &ss) != 0u && ss.has_surface != 0u);
        int32_t best = -1;
        float best_dz = 1.0e30f;
        for (uint32_t i = 0; i < m_domains.size(); ++i) {
            const DomainGrid& g = m_domains[i];
            if (g.key.kind == DomainKind::Enclosure) continue;
            const int32_t gx = g.worldToGridX(pt[0]);
            const int32_t gy = g.worldToGridY(pt[1]);
            if (!g.inBounds(gx, gy)) continue;
            const size_t cidx = static_cast<size_t>(gy * g.width + gx);
            if (DomainGrid::isBlocked(g.cells[cidx])) continue;
            if (has_ss && ss.platform_id != 0u && g.key.platform_id != ss.platform_id) continue;
            if (has_ss && ss.platform_id == 0u && g.key.kind == DomainKind::Platform) continue;
            if (has_ss && ss.surface_kind == OSM_SURFACE_SEA_FLOOR &&
                (g.key.kind == DomainKind::Terrain || g.key.kind == DomainKind::Platform)) {
                continue;
            }
            if (has_ss && ss.surface_kind != OSM_SURFACE_SEA_FLOOR && g.key.kind == DomainKind::Undersea) {
                continue;
            }
            const float dz = std::fabs(pt[2] - g.heights[cidx]);
            if (dz <= 12.0f && dz < best_dz) {
                best_dz = dz;
                best = static_cast<int32_t>(i);
            }
        }
        return best;
    };

    for (const auto& r : raw_roads) {
        if (r.flags == 0u) continue;
        const int32_t d_start = matchEndpointDomain(r.start_xyz);
        const int32_t d_end = matchEndpointDomain(r.end_xyz);
        if (d_start >= 0 && d_end >= 0 && d_start != d_end) {
            DomainLink lnk;
            lnk.from = m_domains[static_cast<size_t>(d_start)].key;
            std::memcpy(lnk.from_pos, r.start_xyz, sizeof(lnk.from_pos));
            lnk.to = m_domains[static_cast<size_t>(d_end)].key;
            std::memcpy(lnk.to_pos, r.end_xyz, sizeof(lnk.to_pos));
            m_links.push_back(lnk);
        }
    }
}

void CityNav::clear() {
    m_cityInfo = {};
    m_hasBuilt = false;
    m_lastFocus[0] = m_lastFocus[1] = m_lastFocus[2] = 0.0f;
    m_lastSignature = 0;
    m_buildings.clear();
    m_buildingIndex.clear();
    m_domains.clear();
    m_domainIndex.clear();
    m_links.clear();
}

const DomainGrid* CityNav::findDomainLocked(const NavDomainKey& key) const {
    const auto it = m_domainIndex.find(key);
    if (it == m_domainIndex.end()) return nullptr;
    return &m_domains[it->second];
}

const DomainGrid* CityNav::findDomain(const NavDomainKey& key) const {
    return findDomainLocked(key);
}

bool CityNav::hasDomain(const NavDomainKey& key) const {
    return findDomainLocked(key) != nullptr;
}

bool CityNav::domainsLinked(const NavDomainKey& a, const NavDomainKey& b) const {
    if (a == b) return true;
    for (const auto& l : m_links) {
        if ((l.from == a && l.to == b) || (l.from == b && l.to == a)) return true;
    }
    return false;
}

uint8_t CityNav::cellKindAt(const NavDomainKey& key, float x, float y) const {
    const DomainGrid* g = findDomainLocked(key);
    if (!g) return kCellWater;
    const int32_t gx = g->worldToGridX(x);
    const int32_t gy = g->worldToGridY(y);
    if (!g->inBounds(gx, gy)) return kCellWater;
    return g->cells[static_cast<size_t>(gy * g->width + gx)];
}

bool CityNav::sampleDomainZ(const NavDomainKey& key, float x, float y, float& out_z) const {
    const DomainGrid* g = findDomainLocked(key);
    if (!g) return false;
    const int32_t gx = g->worldToGridX(x);
    const int32_t gy = g->worldToGridY(y);
    if (!g->inBounds(gx, gy)) return false;
    const size_t idx = static_cast<size_t>(gy * g->width + gx);
    if (g->cells[idx] == kCellWater && g->key.kind == DomainKind::Platform) {
        return false;
    }
    out_z = g->heights[idx];
    return true;
}

bool CityNav::findNearestWalkable(const NavDomainKey& key, float x, float y,
                                  float& out_x, float& out_y, float& out_z) const {
    const DomainGrid* g = findDomainLocked(key);
    if (!g || g->width <= 0 || g->height <= 0) return false;
    const int32_t gx0 = std::max(0, std::min(g->width - 1, g->worldToGridX(x)));
    const int32_t gy0 = std::max(0, std::min(g->height - 1, g->worldToGridY(y)));
    if (!DomainGrid::isBlocked(g->cells[static_cast<size_t>(gy0 * g->width + gx0)])) {
        out_x = x;
        out_y = y;
        out_z = g->heights[static_cast<size_t>(gy0 * g->width + gx0)];
        return true;
    }
    for (int32_t r = 1; r <= 6; ++r) {
        for (int32_t oy = -r; oy <= r; ++oy) {
            for (int32_t ox = -r; ox <= r; ++ox) {
                if (std::abs(ox) != r && std::abs(oy) != r) continue;
                const int32_t nx = gx0 + ox;
                const int32_t ny = gy0 + oy;
                if (!g->inBounds(nx, ny)) continue;
                const size_t idx = static_cast<size_t>(ny * g->width + nx);
                if (!DomainGrid::isBlocked(g->cells[idx])) {
                    out_x = g->gridToWorldX(nx);
                    out_y = g->gridToWorldY(ny);
                    out_z = g->heights[idx];
                    return true;
                }
            }
        }
    }
    return false;
}

bool CityNav::isBuildingRefined(OsmBuilding b) const {
    const auto it = m_buildingIndex.find(b);
    if (it == m_buildingIndex.end()) return false;
    return m_buildings[it->second].refined;
}

bool CityNav::getBuildingEntrance(OsmBuilding b, float& out_x, float& out_y, float& out_z) const {
    const auto it = m_buildingIndex.find(b);
    if (it == m_buildingIndex.end()) return false;
    const CityBuildingState& bs = m_buildings[it->second];
    out_x = bs.entrance_xyz[0];
    out_y = bs.entrance_xyz[1];
    out_z = bs.entrance_xyz[2];
    return true;
}

bool CityNav::findNearestEnclosedShelter(const NavDomainKey& key, const float from_pos[3],
                                         OsmBuilding& out_building, float out_pos[3]) const {
    const DomainGrid* g = findDomainLocked(key);
    if (!g || g->building_indices.empty()) return false;

    float best_dsq = 1.0e30f;
    bool best_refined = false;
    bool found = false;
    for (uint32_t bi : g->building_indices) {
        const CityBuildingState& bs = m_buildings[bi];
        const float dx = bs.entrance_xyz[0] - from_pos[0];
        const float dy = bs.entrance_xyz[1] - from_pos[1];
        const float dsq = dx * dx + dy * dy;
        // Prefer refined design_loaded buildings slightly, or closest shelter.
        const bool better = !found ||
                            (bs.refined && !best_refined && dsq < best_dsq * 2.25f) ||
                            (bs.refined == best_refined && dsq < best_dsq);
        if (better) {
            best_dsq = dsq;
            best_refined = bs.refined;
            out_building = bs.info.handle;
            std::memcpy(out_pos, bs.entrance_xyz, sizeof(bs.entrance_xyz));
            found = true;
        }
    }
    return found;
}

// ---------------------------------------------------------------- Domain A*

bool CityNav::findPathInGrid(const DomainGrid& grid, const float from_pos[3],
                             const float to_pos[3], std::vector<CityWaypoint>& out_path) {
    out_path.clear();
    const int32_t sx = std::max(0, std::min(grid.width - 1, grid.worldToGridX(from_pos[0])));
    const int32_t sy = std::max(0, std::min(grid.height - 1, grid.worldToGridY(from_pos[1])));
    const int32_t gx = std::max(0, std::min(grid.width - 1, grid.worldToGridX(to_pos[0])));
    const int32_t gy = std::max(0, std::min(grid.height - 1, grid.worldToGridY(to_pos[1])));

    if (DomainGrid::isBlocked(grid.cells[static_cast<size_t>(sy * grid.width + sx)]) ||
        DomainGrid::isBlocked(grid.cells[static_cast<size_t>(gy * grid.width + gx)])) {
        return false;
    }

    const int32_t total = grid.width * grid.height;
    constexpr float kInf = 1.0e30f;
    std::vector<float> g_score(static_cast<size_t>(total), kInf);
    std::vector<int32_t> parent(static_cast<size_t>(total), -1);
    std::vector<uint8_t> closed(static_cast<size_t>(total), 0);

    struct Node {
        float f;
        int32_t idx;
        bool operator>(const Node& o) const { return f > o.f; }
    };
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;

    const int32_t sidx = sy * grid.width + sx;
    const int32_t gidx = gy * grid.width + gx;
    g_score[static_cast<size_t>(sidx)] = 0.0f;
    auto heuristic = [&](int32_t x, int32_t y) {
        const float dx = static_cast<float>(gx - x);
        const float dy = static_cast<float>(gy - y);
        return std::sqrt(dx * dx + dy * dy) * 0.55f;
    };
    open.push({ heuristic(sx, sy), sidx });

    static constexpr int32_t kDirs[8][2] = {
        { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
        { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
    };
    static constexpr float kDirLen[8] = {
        1.0f, 1.0f, 1.0f, 1.0f,
        1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f
    };

    bool reached = (sidx == gidx);
    while (!open.empty() && !reached) {
        const Node cur = open.top();
        open.pop();
        if (closed[static_cast<size_t>(cur.idx)]) continue;
        if (cur.idx == gidx) {
            reached = true;
            break;
        }
        closed[static_cast<size_t>(cur.idx)] = 1u;

        const int32_t cx = cur.idx % grid.width;
        const int32_t cy = cur.idx / grid.width;
        for (int d = 0; d < 8; ++d) {
            const int32_t nx = cx + kDirs[d][0];
            const int32_t ny = cy + kDirs[d][1];
            if (!grid.inBounds(nx, ny)) continue;
            const int32_t nidx = ny * grid.width + nx;
            if (closed[static_cast<size_t>(nidx)]) continue;
            const uint8_t ncell = grid.cells[static_cast<size_t>(nidx)];
            if (DomainGrid::isBlocked(ncell)) continue;

            // Strict diagonal corner-cutting prevention (keeps fences & hulls watertight!).
            if (d >= 4) {
                const uint8_t c1 = grid.cells[static_cast<size_t>(cy * grid.width + nx)];
                const uint8_t c2 = grid.cells[static_cast<size_t>(ny * grid.width + cx)];
                if (DomainGrid::isBlocked(c1) || DomainGrid::isBlocked(c2)) continue;
            }

            const float step = kDirLen[d] * cellCost(ncell);
            // Keep a comfortable buffer away from building walls, fences, cliffs, and water when open space exists.
            float wall_pen = 0.0f;
            for (int wd = 0; wd < 8; ++wd) {
                const int32_t wx = nx + kDirs[wd][0];
                const int32_t wy = ny + kDirs[wd][1];
                if (!grid.inBounds(wx, wy) ||
                    DomainGrid::isBlocked(grid.cells[static_cast<size_t>(wy * grid.width + wx)])) {
                    wall_pen = 1.2f;
                    break;
                }
            }
            const float ng = g_score[static_cast<size_t>(cur.idx)] + step + wall_pen;
            if (ng < g_score[static_cast<size_t>(nidx)]) {
                g_score[static_cast<size_t>(nidx)] = ng;
                parent[static_cast<size_t>(nidx)] = cur.idx;
                open.push({ ng + heuristic(nx, ny), nidx });
            }
        }
    }

    if (!reached) return false;

    std::vector<int32_t> rev;
    for (int32_t i = gidx; i != sidx && i >= 0; i = parent[static_cast<size_t>(i)]) {
        rev.push_back(i);
    }
    rev.push_back(sidx);
    std::reverse(rev.begin(), rev.end());

    out_path.reserve(rev.size());
    for (size_t i = 0; i < rev.size(); ++i) {
        const int32_t idx = rev[i];
        const int32_t x = idx % grid.width;
        const int32_t y = idx / grid.width;
        CityWaypoint wp;
        wp.domain = grid.key;
        if (i == 0) {
            wp.pos[0] = from_pos[0];
            wp.pos[1] = from_pos[1];
        } else if (i + 1 == rev.size()) {
            wp.pos[0] = to_pos[0];
            wp.pos[1] = to_pos[1];
        } else {
            wp.pos[0] = grid.gridToWorldX(x);
            wp.pos[1] = grid.gridToWorldY(y);
        }
        wp.pos[2] = grid.heights[static_cast<size_t>(idx)];
        wp.up[0] = 0.0f; wp.up[1] = 0.0f; wp.up[2] = 1.0f;
        out_path.push_back(wp);
    }
    return true;
}

bool CityNav::findPath(const NavDomainKey& from_domain, const float from_pos[3],
                       const NavDomainKey& to_domain, const float to_pos[3],
                       std::vector<CityWaypoint>& out_path) const {
    out_path.clear();
    const DomainGrid* ga = findDomainLocked(from_domain);
    if (!ga) return false;
    if (from_domain == to_domain) {
        return findPathInGrid(*ga, from_pos, to_pos, out_path);
    }

    const DomainGrid* gb = findDomainLocked(to_domain);
    if (!gb) return false;
    for (const auto& lnk : m_links) {
        const bool fwd = (lnk.from == from_domain && lnk.to == to_domain);
        const bool rev = (lnk.from == to_domain && lnk.to == from_domain);
        if (!fwd && !rev) continue;
        const float* p_exit = fwd ? lnk.from_pos : lnk.to_pos;
        const float* p_enter = fwd ? lnk.to_pos : lnk.from_pos;
        std::vector<CityWaypoint> leg1, leg2;
        if (findPathInGrid(*ga, from_pos, p_exit, leg1) &&
            findPathInGrid(*gb, p_enter, to_pos, leg2)) {
            out_path = std::move(leg1);
            out_path.insert(out_path.end(), leg2.begin(), leg2.end());
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- Settlement classification

uint32_t CityNav::classifySettlement(const OsmCityInfo& info,
                                     const std::vector<CityBuildingState>& buildings) {
    if (info.settlement_kind == OSM_SETTLEMENT_CITY ||
        info.settlement_kind == OSM_SETTLEMENT_MILITARY_BASE ||
        info.settlement_kind == OSM_SETTLEMENT_OUTPOST) {
        return info.settlement_kind;
    }
    if (info.capitol_id == 0u) {
        for (const auto& bs : buildings) {
            if (bs.info.is_military != 0u) return OSM_SETTLEMENT_MILITARY_BASE;
        }
        return OSM_SETTLEMENT_OUTPOST;
    }
    return OSM_SETTLEMENT_CITY;
}

bool CityNav::isWeatherHazard(const OsmCityInfo& info) {
    return info.wx_condition >= 2u || info.hazard_kind != 0u;
}

bool CityNav::isNight(const OsmCityInfo& info) {
    return info.sun_level < 0.25f && info.sun_elev_rad <= 0.05f;
}

uint32_t CityNav::computeTargetCityNpcCount(const OsmCityInfo& info,
                                            const std::vector<CityBuildingState>& buildings,
                                            Density density) {
    const uint32_t kind = classifySettlement(info, buildings);
    const float mult = densityMultiplier(density);
    const float morale_factor = info.has_morale ?
        (0.75f + 0.45f * std::max(0.0f, std::min(1.0f, info.morale_x100 / 100.0f))) : 1.0f;
    const float night_factor = isNight(info) ? 0.45f : 1.0f;

    float base = 0.0f;
    if (kind == OSM_SETTLEMENT_MILITARY_BASE) {
        uint32_t mil_b = 0;
        for (const auto& bs : buildings) {
            if (bs.info.is_military != 0u) ++mil_b;
        }
        base = 6.0f + static_cast<float>(std::max<uint32_t>(mil_b, 1u)) * 3.0f +
               static_cast<float>(info.residents) * 0.25f;
        const int n = static_cast<int>(std::lround(base * mult * (isNight(info) ? 0.75f : 1.0f)));
        return static_cast<uint32_t>(std::max(4, std::min(160, n)));
    }

    if (kind == OSM_SETTLEMENT_OUTPOST) {
        base = 4.0f + static_cast<float>(buildings.size()) * 2.0f +
               static_cast<float>(info.residents) * 0.5f;
        const int n = static_cast<int>(std::lround(base * mult * (isNight(info) ? 0.65f : 1.0f)));
        return static_cast<uint32_t>(std::max(3, std::min(80, n)));
    }

    // Standard Capitol / city.
    if (info.residents == 0u && buildings.empty()) return 0u;
    base = 4.0f + static_cast<float>(buildings.size()) * 1.5f +
           std::min(180.0f, static_cast<float>(info.residents) * 0.45f);
    const int n = static_cast<int>(std::lround(base * mult * morale_factor * night_factor));
    return static_cast<uint32_t>(std::max(2, std::min(250, n)));
}

CityBuildingCategory CityNav::classifyBuildingIndustry(const OsmBuildingInfo& b) {
    // TODO(Writer B)
    (void)b;
    return CityBuildingCategory::Infrastructure;
}

std::vector<CityPlazaCandidate> CityNav::rankCityPlazas(const NavDomainKey& domain) const {
    // TODO(Writer B)
    (void)domain;
    return {};
}

bool CityNav::nearestBoundaryCell(const DomainGrid& grid,
                                  const float from_pos[3],
                                  const float toward_xyz[3],
                                  float out_pos[3]) {
    // TODO(Writer B)
    (void)grid;
    (void)from_pos;
    (void)toward_xyz;
    if (out_pos) {
        out_pos[0] = 0.0f;
        out_pos[1] = 0.0f;
        out_pos[2] = 0.0f;
    }
    return false;
}

const ShipNavData* CityNav::getOrBuildInteriorNav(OsmBuilding building) {
    // TODO(Writer B)
    (void)building;
    return nullptr;
}

} // namespace npc
