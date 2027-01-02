// SPDX-License-Identifier: MIT
// A world and a city for the tests, reckoned in double by the game's own formulas and apart from the mod's code.
#pragma once

#include "osm.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mock {

constexpr double kPi = 3.14159265358979323846;

// `e`, `n` are feet along the ground from a chosen spot.
struct World {
    uint32_t kind = 2;
    double radius = 2818897.64;
    double lat0 = 0.0, lon0 = 0.0; // globes
    double x0 = 0.0, y0 = 0.0;     // rings: along the ring, and across it

    void basis(double e, double n, double east[3], double north[3], double up[3]) const {
        if (kind == 2) {
            const double a = (x0 + e) / radius;
            up[0] = -std::sin(a);  up[1] = 0;    up[2] = std::cos(a);
            east[0] = std::cos(a); east[1] = 0;  east[2] = std::sin(a);
            north[0] = 0;          north[1] = 1; north[2] = 0;
            return;
        }
        // Along the great circle that leaves the spot towards (e, n).
        const double cl = std::cos(lat0), sl = std::sin(lat0), co = std::cos(lon0), so = std::sin(lon0);
        const double u0[3] = { cl * co, cl * so, sl }, e0[3] = { -so, co, 0 }, n0[3] = { -sl * co, -sl * so, cl };
        const double r = std::sqrt(e * e + n * n), t = r / radius;
        const double ce = r > 1e-9 ? e / r : 1, cn = r > 1e-9 ? n / r : 0;
        for (int k = 0; k < 3; ++k) {
            const double d = e0[k] * ce + n0[k] * cn, c = -e0[k] * cn + n0[k] * ce;
            up[k] = u0[k] * std::cos(t) + d * std::sin(t);
            const double dd = -u0[k] * std::sin(t) + d * std::cos(t);
            east[k] = dd * ce - c * cn;
            north[k] = dd * cn + c * ce;
        }
    }
    void place(double e, double n, double alt, float out[3]) const {
        if (kind == 2) {
            const double a = (x0 + e) / radius, h = radius - alt;
            out[0] = float(std::sin(a) * h);
            out[1] = float(y0 + n);
            out[2] = float(radius - std::cos(a) * h);
            return;
        }
        double ea[3], no[3], up[3];
        basis(e, n, ea, no, up);
        for (int k = 0; k < 3; ++k) out[k] = float(up[k] * (radius + alt));
    }
    double altitude(const float p[3]) const {
        if (kind == 2) return radius - std::hypot(double(p[0]), radius - p[2]);
        return std::sqrt(double(p[0]) * p[0] + double(p[1]) * p[1] + double(p[2]) * p[2]) - radius;
    }
    void flat(const float p[3], double& e, double& n) const {
        if (kind == 2) {
            e = radius * std::atan2(double(p[0]), radius - p[2]) - x0;
            n = p[1] - y0;
            return;
        }
        double ea[3], no[3], up[3], x = 0, y = 0, z = 0;
        basis(0, 0, ea, no, up);
        for (int k = 0; k < 3; ++k) {
            x += p[k] * ea[k];
            y += p[k] * no[k];
            z += p[k] * up[k];
        }
        const double r = std::sqrt(x * x + y * y), t = std::atan2(r, z);
        e = r > 1e-9 ? x / r * t * radius : 0;
        n = r > 1e-9 ? y / r * t * radius : 0;
    }
};

struct City {
    struct Deck { uint32_t id; double e, n, half, alt; };
    struct Box { double e, n, alt, turn, hx, hy, hz; bool solid; };

    OsmHost table = {};
    World w;
    OsmCityInfo city = {};
    std::vector<OsmBuildingInfo> buildings;
    std::vector<OsmRoadSegment> roads;
    std::vector<OsmFenceSegment> fences;
    std::vector<Deck> decks;
    std::vector<Box> boxes;
    double base = 40.0, hill = 12.0;
    double lake_e = 1.0e9, lake_n = 0, lake_r = 0;
    uint32_t samples = 0;

    double ground(double e, double n) const { return base + hill * std::sin(e / 260.0) * std::cos(n / 310.0); }

    template <typename T>
    static uint32_t give(const std::vector<T>& v, T* out, uint32_t stride, uint32_t most) {
        if (!out || !most) return uint32_t(v.size());
        const uint32_t n = std::min<uint32_t>(most, uint32_t(v.size()));
        for (uint32_t i = 0; i < n; ++i) std::memcpy(reinterpret_cast<uint8_t*>(out) + size_t(i) * stride, &v[i], sizeof(T));
        return uint32_t(v.size());
    }
    void sample(const float at[3], float ref, OsmSurfaceSample* out) {
        ++samples;
        double e, n;
        w.flat(at, e, n);
        double alt = ground(e, n);
        out->size = sizeof(*out);
        out->has_surface = 1;
        out->surface_kind = OSM_SURFACE_TERRAIN;
        out->platform_id = 0;
        out->sea_depth_ft = std::hypot(e - lake_e, n - lake_n) < lake_r ? 9.0f : 0.0f;
        for (const Deck& d : decks) {
            if (std::fabs(e - d.e) <= d.half && std::fabs(n - d.n) <= d.half && std::fabs(d.alt - ref) < std::fabs(alt - ref)) {
                alt = d.alt;
                out->surface_kind = OSM_SURFACE_PLATFORM;
                out->platform_id = d.id;
                out->sea_depth_ft = 0;
            }
        }
        out->alt_msl = float(alt);
        w.place(e, n, alt, out->surface_xyz);
    }
    static City* of(void* s) { return static_cast<City*>(s); }

    // Puts the city behind a host table, which may be another test's.
    void attach(OsmHost& t) {
        t.city_buildings = [](void* s, OsmBuildingInfo* o, uint32_t st, uint32_t m) { return give(of(s)->buildings, o, st, m); };
        t.world_roads = [](void* s, OsmRoadSegment* o, uint32_t st, uint32_t m) { return give(of(s)->roads, o, st, m); };
        t.city_fences = [](void* s, OsmFenceSegment* o, uint32_t st, uint32_t m) { return give(of(s)->fences, o, st, m); };
        t.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* o) {
            of(s)->sample(at, ref, o);
            return 1u;
        };
    }
    void reset(const World& world) {
        *this = City{};
        w = world;
        table.size = sizeof(table);
        table.version = OSM_API_VERSION;
        table.self = this;
        attach(table);
        osm_host = &table;
        city.size = sizeof(city);
        city.settlement_kind = OSM_SETTLEMENT_CITY;
        city.capitol_id = 7;
        city.has_air = 1;
        city.sun_level = 1.0f;
        std::strcpy(city.resident_species, "human");
    }

    uint32_t add(uint32_t industry, double e, double n, double alt, double turn, double hx, double hy, double hz,
                 uint32_t plat = 0, bool door = true) {
        OsmBuildingInfo b = {};
        b.handle = uint32_t(buildings.size()) * 7 + 101;
        b.industry_type = industry;
        b.capitol_id = 7;
        b.platform_id = plat;
        b.design_loaded = 1;
        b.residents = 10;
        double ea[3], no[3], up[3];
        float o[3];
        w.basis(e, n, ea, no, up);
        w.place(e, n, alt, o);
        const double c = std::cos(turn), s = std::sin(turn);
        for (int k = 0; k < 3; ++k) {
            b.transform[k * 4] = float(ea[k] * c + no[k] * s);
            b.transform[k * 4 + 1] = float(-ea[k] * s + no[k] * c);
            b.transform[k * 4 + 2] = float(up[k]);
            b.transform[k * 4 + 3] = o[k];
            if (door) b.entrances[0][k] = float(o[k] - b.transform[k * 4 + 1] * hy);
        }
        b.hull_min[0] = float(-hx);
        b.hull_min[1] = float(-hy);
        b.hull_max[0] = float(hx);
        b.hull_max[1] = float(hy);
        b.hull_max[2] = float(hz);
        std::memcpy(b.site_min, b.hull_min, sizeof(b.site_min));
        std::memcpy(b.site_max, b.hull_max, sizeof(b.site_max));
        b.entrance_count = door ? 1 : 0;
        buildings.push_back(b);
        boxes.push_back({ e, n, alt, turn, hx, hy, hz, !(industry >= 36 && industry <= 38) && industry != 1 && industry != 114 });
        return b.handle;
    }
    void platform(uint32_t id, double e, double n, double half, double alt) {
        add(36, e, n, alt - 10, 0, half, half, 10, id, false);
        decks.push_back({ id, e, n, half, alt });
    }
    // The game's roads come in short pieces that follow the ground.
    void road(double e0, double n0, double e1, double n1, float width) {
        const int k = std::max(1, int(std::ceil(std::hypot(e1 - e0, n1 - n0) / 150.0)));
        for (int i = 0; i < k; ++i) {
            OsmRoadSegment r = {};
            r.road_type = 20;
            r.width_ft = width;
            for (int end = 0; end < 2; ++end) {
                const double t = double(i + end) / k, e = e0 + (e1 - e0) * t, n = n0 + (n1 - n0) * t;
                w.place(e, n, ground(e, n), end ? r.end_xyz : r.start_xyz);
            }
            roads.push_back(r);
        }
    }
    // Blocks of 200 ft, some 190 buildings of all kinds, a square and a park, one platform with a tavern on it and an
    // empty one: made after the owner's city.
    void bigCity() {
        city.residents = 32000;
        static const uint32_t kinds[16] = { 20, 22, 105, 104, 75, 22, 121, 20, 124, 103, 21, 102, 100, 120, 88, 22 };
        uint32_t k = 0;
        for (int x = -6; x <= 6; ++x) road(x * 200.0, -1000, x * 200.0, 1000, 24);
        for (int y = -5; y <= 5; ++y) road(-1200, y * 200.0, 1200, y * 200.0, 24);
        for (int x = -6; x < 6; ++x) {
            for (int y = -5; y < 5; ++y) {
                const double e = x * 200.0 + 100, n = y * 200.0 + 100;
                if ((x == 0 && y == 0) || (x == -2 && y == 1)) {
                    add(x == 0 ? 1 : 114, e, n, ground(e, n) - 1, 0, 70, 70, 4, 0, false);
                } else if (x == 3 && y == 2) {
                    platform(900, e, n, 80, ground(e, n) + 180);
                    add(105, e, n + 30, ground(e, n) + 180, 0, 20, 16, 25, 900);
                } else if (x == -4 && y == -2) {
                    platform(901, e, n, 90, ground(e, n) + 260);
                } else {
                    const double tall = 30 + double((k * 37) % 9) * 30;
                    const double turn = 0.2 * double(k % 3);
                    add(kinds[k++ % 16], e - 40, n, ground(e - 40, n), turn, 28, 34, tall);
                    if (k % 3) add(kinds[k++ % 16], e + 42, n + 5, ground(e + 42, n + 5), 0, 26, 30, tall * 0.6);
                }
            }
        }
    }
    bool inBuilding(const float p[3], double slack) const {
        double e, n;
        w.flat(p, e, n);
        const double alt = w.altitude(p);
        for (const Box& b : boxes) {
            if (!b.solid) continue;
            const double de = e - b.e, dn = n - b.n;
            const double x = de * std::cos(b.turn) + dn * std::sin(b.turn), y = -de * std::sin(b.turn) + dn * std::cos(b.turn);
            if (std::fabs(x) < b.hx - slack && std::fabs(y) < b.hy - slack && alt > b.alt - 3 && alt < b.alt + b.hz) return true;
        }
        return false;
    }
    // Feet between somebody's feet and the nearest surface.
    double standsOff(const float p[3]) const {
        double e, n;
        w.flat(p, e, n);
        const double alt = w.altitude(p);
        double best = alt - ground(e, n);
        for (const Deck& d : decks) {
            if (std::fabs(e - d.e) <= d.half + 2 && std::fabs(n - d.n) <= d.half + 2 && std::fabs(alt - d.alt) < std::fabs(best)) best = alt - d.alt;
        }
        return best;
    }
};

} // namespace mock
