// SPDX-License-Identifier: MIT
// The API's structs lie the same for every compiler that builds a mod or a host, keeping every 1.0 prefix byte-identical
// while checking API 1.1 trailing fields against cases/layout.json.
// By hand, from this folder:   g++ -std=c++17 -Wall -Wextra -I../../api api_layout.cpp -o <somewhere>/api_layout && api_layout
// With --json it prints cases/layout.json, which Drydock's side is held to.
#define OSM_MAIN
#include "osm.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

OSM_NO_DISPLAYS
OSM_NO_EVENTS
int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}

namespace {

struct Row {
    const char* of;    // the struct
    const char* field; // null: the struct's size
    const char* type;  // u32, f32 or text
    size_t count;      // of the numbers, or bytes of text
    size_t is, bytes;  // where it lies and how long it is
    size_t should;     // expected offset / size in API 1.1
};

#define SIZE(S, should) {#S, nullptr, "", 0, sizeof(S), sizeof(S), should}
#define U32(S, f, should) {#S, #f, "u32", sizeof(S::f) / 4, offsetof(S, f), sizeof(S::f), should}
#define F32(S, f, should) {#S, #f, "f32", sizeof(S::f) / 4, offsetof(S, f), sizeof(S::f), should}
#define TEXT(S, f, should) {#S, #f, "text", sizeof(S::f), offsetof(S, f), sizeof(S::f), should}

const Row kRows[] = {
    SIZE(OsmShipState, 448),
    U32(OsmShipState, size, 0),
    U32(OsmShipState, has, 4),
    U32(OsmShipState, alert, 8),
    U32(OsmShipState, on, 12),
    U32(OsmShipState, fitted, 16),
    F32(OsmShipState, structure, 20),
    F32(OsmShipState, worst_system, 24),
    F32(OsmShipState, fuel, 28),
    F32(OsmShipState, capacitor, 32),
    F32(OsmShipState, shields, 36),
    F32(OsmShipState, sensor_range_ft, 60),
    F32(OsmShipState, speed_fps, 64),
    TEXT(OsmShipState, name, 68),
    TEXT(OsmShipState, design, 132),
    F32(OsmShipState, forward, 196),
    F32(OsmShipState, up, 208),
    F32(OsmShipState, velocity_fps, 220),
    F32(OsmShipState, altitude_ft, 232),
    F32(OsmShipState, gravity_fps2, 236),
    U32(OsmShipState, in_atmosphere, 240),
    U32(OsmShipState, ftl_state, 244),
    F32(OsmShipState, ftl_charge, 248),
    F32(OsmShipState, ftl_power_need, 252),
    TEXT(OsmShipState, ftl_dest, 256),
    U32(OsmShipState, target_id, 320),
    F32(OsmShipState, target_range_ft, 324),
    F32(OsmShipState, target_shield_avg, 328),
    U32(OsmShipState, target_stance, 332),
    U32(OsmShipState, bays_total, 336),
    U32(OsmShipState, bays_ready, 340),
    U32(OsmShipState, turrets_total, 344),
    U32(OsmShipState, turrets_ready, 348),
    U32(OsmShipState, incoming_missiles, 352),
    U32(OsmShipState, throttle, 356),
    F32(OsmShipState, capacitor_units, 360),
    F32(OsmShipState, capacitor_most, 364),
    F32(OsmShipState, shield_units, 368),
    F32(OsmShipState, shield_units_working, 372),
    U32(OsmShipState, warp_setting, 376),
    U32(OsmShipState, burning, 380),
    TEXT(OsmShipState, place, 384),

    SIZE(OsmContact, 172),
    U32(OsmContact, id, 0),
    U32(OsmContact, kind, 4),
    U32(OsmContact, stance, 8),
    U32(OsmContact, flags, 12),
    F32(OsmContact, at, 16),
    TEXT(OsmContact, name, 28),
    TEXT(OsmContact, line, 92),
    F32(OsmContact, velocity_fps, 156),
    F32(OsmContact, plane_ft, 168),

    SIZE(OsmSystem, 96),
    U32(OsmSystem, kind, 0),
    U32(OsmSystem, part, 4),
    U32(OsmSystem, placed, 8),
    F32(OsmSystem, left, 12),
    F32(OsmSystem, at, 16),
    U32(OsmSystem, on, 28),
    TEXT(OsmSystem, name, 32),

    SIZE(OsmStation, 24),
    U32(OsmStation, part, 0),
    U32(OsmStation, kind, 4),
    U32(OsmStation, who, 8),
    F32(OsmStation, at, 12),

    SIZE(OsmEvent, 48),
    U32(OsmEvent, size, 0),
    U32(OsmEvent, kind, 4),
    U32(OsmEvent, side, 8),
    U32(OsmEvent, system, 12),
    U32(OsmEvent, part, 16),
    U32(OsmEvent, contact, 20),
    F32(OsmEvent, value, 24),
    F32(OsmEvent, at, 28),
    U32(OsmEvent, flags, 40),
    F32(OsmEvent, severity, 44),

    SIZE(OsmDisplayInfo, 172),
    U32(OsmDisplayInfo, size, 0),
    U32(OsmDisplayInfo, ship, 4),
    F32(OsmDisplayInfo, at, 8),
    F32(OsmDisplayInfo, width_ft, 20),
    F32(OsmDisplayInfo, height_ft, 24),
    U32(OsmDisplayInfo, px_w, 28),
    U32(OsmDisplayInfo, px_h, 32),
    U32(OsmDisplayInfo, hologram, 36),
    U32(OsmDisplayInfo, look, 40),
    U32(OsmDisplayInfo, high, 44),
    U32(OsmDisplayInfo, scale_100, 48),
    TEXT(OsmDisplayInfo, kind, 52),
    TEXT(OsmDisplayInfo, options, 84),
    F32(OsmDisplayInfo, raise_ft, 148),
    U32(OsmDisplayInfo, building, 152),
    F32(OsmDisplayInfo, place, 156),
    U32(OsmDisplayInfo, holo, 168),

    SIZE(OsmLight, 52),
    F32(OsmLight, at, 0),
    F32(OsmLight, dir, 12),
    F32(OsmLight, rgb, 24),
    F32(OsmLight, range_ft, 36),
    F32(OsmLight, cos_inner, 40),
    F32(OsmLight, cos_outer, 44),
    U32(OsmLight, aboard_only, 48),

    SIZE(OsmParticle, 56),
    F32(OsmParticle, at, 0),
    F32(OsmParticle, vel, 12),
    F32(OsmParticle, size_start, 24),
    F32(OsmParticle, size_end, 28),
    U32(OsmParticle, rgba_start, 32),
    U32(OsmParticle, rgba_end, 36),
    F32(OsmParticle, lifetime, 40),
    F32(OsmParticle, drag, 44),
    F32(OsmParticle, gravity, 48),
    U32(OsmParticle, style, 52),

    SIZE(OsmTaggedPart, 164),
    U32(OsmTaggedPart, part, 0),
    U32(OsmTaggedPart, part_type, 4),
    U32(OsmTaggedPart, is_room, 8),
    F32(OsmTaggedPart, min, 12),
    F32(OsmTaggedPart, max, 24),
    TEXT(OsmTaggedPart, group, 36),

    SIZE(OsmRoom, 68),
    TEXT(OsmRoom, name, 0),
    F32(OsmRoom, air, 64),

    SIZE(OsmNeed, 68),
    TEXT(OsmNeed, name, 0),
    U32(OsmNeed, count, 64),

    SIZE(OsmShot, 36),
    U32(OsmShot, id, 0),
    U32(OsmShot, by, 4),
    F32(OsmShot, from, 8),
    F32(OsmShot, to, 20),
    F32(OsmShot, age, 32),

    SIZE(OsmWeapon, 28),
    U32(OsmWeapon, part, 0),
    U32(OsmWeapon, kind, 4),
    U32(OsmWeapon, number, 8),
    U32(OsmWeapon, state, 12),
    F32(OsmWeapon, at, 16),

    SIZE(OsmWhere, 20),
    U32(OsmWhere, size, 0),
    U32(OsmWhere, at, 4),
    U32(OsmWhere, aboard, 8),
    U32(OsmWhere, breathable, 12),
    U32(OsmWhere, night, 16),

    SIZE(OsmMapStar, 84),
    U32(OsmMapStar, id, 0),
    U32(OsmMapStar, flags, 4),
    F32(OsmMapStar, at, 8),
    TEXT(OsmMapStar, name, 20),

    SIZE(OsmMapLane, 12),
    U32(OsmMapLane, from, 0),
    U32(OsmMapLane, to, 4),
    U32(OsmMapLane, explored, 8),
};

void json()
{
    std::printf("{\n  \"about\": \"Printed by hook/tests/api_layout.cpp --json. Each field: where it lies, in bytes, its type, and how many numbers or bytes of text.\"");
    for (const Row& r : kRows) {
        if (!r.field)
            std::printf("%s,\n  \"%s\": {\n    \"bytes\": %zu", &r == kRows ? "" : "\n  }", r.of, r.is);
        else
            std::printf(",\n    \"%s\": [%zu, \"%s\", %zu]", r.field, r.is, r.type, r.count);
    }
    std::printf("\n  }\n}\n");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "--json")) {
        json();
        return 0;
    }
    int wrong = 0;
    size_t end = 0; // where the next field begins, as nothing may be left out between two
    for (const Row& r : kRows) {
        if (r.is != r.should) {
            std::printf("%s.%s is at %zu, not %zu\n", r.of, r.field ? r.field : "size of it", r.is, r.should);
            wrong++;
        }
        if (r.field && r.is != end) {
            std::printf("%s.%s: the table leaves out what is at %zu\n", r.of, r.field, end);
            wrong++;
        }
        end = r.field ? r.is + r.bytes : 0;
    }
    // Check 1.0/1.1 prefix boundaries and API 1.2 function table sizes.
    if (offsetof(OsmHost, log) != 8 + sizeof(void*) || offsetof(OsmHost, ship_pace) != 8 + 26 * sizeof(void*) ||
        offsetof(OsmHost, rooms) != 8 + 52 * sizeof(void*) || sizeof(OsmHost) != 8 + 70 * sizeof(void*) ||
        offsetof(OsmMod, ship_draw) != 8 + 6 * sizeof(void*) || sizeof(OsmMod) != 8 + 7 * sizeof(void*)) {
        std::printf("the tables of functions have changed\n");
        wrong++;
    }
    // A mod takes a host of its own version, and none that is older or of another major version.
    OsmHost host = {};
    host.size = sizeof host;
    OsmMod mod = {};
    mod.size = sizeof mod;
    const uint32_t versions[] = {OSM_API_VERSION, OSM_API_VERSION + 1, (OSM_API_MAJOR + 1u) << 16, (OSM_API_MAJOR - 1u) << 16 | 9u};
    const int takes[] = {1, 1, 0, 0};
    for (int i = 0; i < 4; i++) {
        host.version = versions[i];
        if (osm_mod_entry(&host, &mod) != takes[i]) {
            std::printf("a host of version %u.%u is %staken\n", versions[i] >> 16, versions[i] & 0xffffu, takes[i] ? "not " : "");
            wrong++;
        }
    }
    std::printf(wrong ? "api_layout: %d wrong\n" : "api_layout: %d wrong, all as in version 1.2\n", wrong);
    return wrong != 0;
}
