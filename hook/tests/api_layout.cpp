// SPDX-License-Identifier: MIT
// The API's structs lie the same for every compiler that builds a mod or a host, keeping every 1.0 prefix byte-identical
// while checking API 1.1 trailing fields against cases/layout.json.
// By hand, from this folder:   g++ -std=c++17 -Wall -Wextra -I../../api api_layout.cpp -o <somewhere>/api_layout && api_layout
// With --json it prints cases/layout.json, which Drydock's side is held to.
#define OSM_HAS_SHIP_DRAW
#define OSM_HAS_WORLD_TICK
#define OSM_HAS_BUILDING_DRAW
#define OSM_MAIN
#include "osm.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

OSM_NO_DISPLAYS
OSM_NO_EVENTS
OSM_NO_SHIP_DRAW
OSM_NO_WORLD_TICK
OSM_NO_BUILDING_DRAW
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
    SIZE(OsmShipState, 600),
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
    U32(OsmShipState, crew_capacity, 448),
    U32(OsmShipState, empire_id, 452),
    TEXT(OsmShipState, dominant_species, 456),
    U32(OsmShipState, ship_structure, 520),
    U32(OsmShipState, ship_flags, 524),
    F32(OsmShipState, trade_range_ft, 528),
    U32(OsmShipState, park_spacecraft, 532),
    F32(OsmShipState, repair_secs, 536),
    F32(OsmShipState, cargo_used, 540),
    F32(OsmShipState, cargo_cap, 544),
    U32(OsmShipState, parent_ship, 548),
    F32(OsmShipState, to_parent, 552),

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

    /* API 1.3 structs */
    SIZE(OsmArchetypeDesc, 344),
    TEXT(OsmArchetypeDesc, species_key, 0),
    U32(OsmArchetypeDesc, dna_hash, 64),
    U32(OsmArchetypeDesc, chroma, 68),
    U32(OsmArchetypeDesc, outfit_kind, 72),
    U32(OsmArchetypeDesc, accent_rgba_primary, 76),
    U32(OsmArchetypeDesc, accent_rgba_secondary, 80),
    F32(OsmArchetypeDesc, body_scale_hint, 84),
    TEXT(OsmArchetypeDesc, custom_pack_id, 88),
    TEXT(OsmArchetypeDesc, custom_rig_file, 152),
    TEXT(OsmArchetypeDesc, outfit_pack_id, 216),
    TEXT(OsmArchetypeDesc, outfit_tex_file, 280),

    SIZE(OsmActorInstance, 112),
    U32(OsmActorInstance, actor_id, 0),
    U32(OsmActorInstance, archetype, 4),
    F32(OsmActorInstance, xform, 8),
    U32(OsmActorInstance, clip_a, 56),
    U32(OsmActorInstance, clip_b, 60),
    F32(OsmActorInstance, phase_a, 64),
    F32(OsmActorInstance, phase_b, 68),
    F32(OsmActorInstance, blend, 72),
    F32(OsmActorInstance, head_yaw, 76),
    F32(OsmActorInstance, head_pitch, 80),
    U32(OsmActorInstance, tint_rgba, 84),
    F32(OsmActorInstance, light, 88),
    U32(OsmActorInstance, prop_mesh, 104),
    U32(OsmActorInstance, flags, 108),

    SIZE(OsmFloorSample, 100),
    U32(OsmFloorSample, size, 0),
    F32(OsmFloorSample, floor_z, 4),
    F32(OsmFloorSample, normal, 8),
    F32(OsmFloorSample, ceiling_z, 20),
    U32(OsmFloorSample, room_id, 24),
    TEXT(OsmFloorSample, room_name, 28),
    U32(OsmFloorSample, in_gravity_well, 92),
    U32(OsmFloorSample, has_floor, 96),

    SIZE(OsmWalkRoom, 128),
    U32(OsmWalkRoom, room_id, 0),
    TEXT(OsmWalkRoom, name, 4),
    U32(OsmWalkRoom, room_type, 68),
    U32(OsmWalkRoom, access, 72),
    U32(OsmWalkRoom, gravity_type, 76),
    F32(OsmWalkRoom, gravity_up, 80),
    F32(OsmWalkRoom, air, 92),
    U32(OsmWalkRoom, light_state, 96),
    U32(OsmWalkRoom, sunlit, 100),
    F32(OsmWalkRoom, bbox_min, 104),
    F32(OsmWalkRoom, bbox_max, 116),

    SIZE(OsmWalkEdge, 108),
    U32(OsmWalkEdge, edge_id, 0),
    U32(OsmWalkEdge, edge_kind, 4),
    U32(OsmWalkEdge, from_room, 8),
    U32(OsmWalkEdge, to_room, 12),
    U32(OsmWalkEdge, part_id, 16),
    F32(OsmWalkEdge, p0, 20),
    F32(OsmWalkEdge, p1, 32),
    U32(OsmWalkEdge, access, 44),
    U32(OsmWalkEdge, open, 48),
    U32(OsmWalkEdge, locked, 52),
    U32(OsmWalkEdge, lift_id, 56),
    U32(OsmWalkEdge, stop_index, 60),
    TEXT(OsmWalkEdge, stop_name, 64),
    F32(OsmWalkEdge, gravity_up, 96),

    SIZE(OsmWalkSpot, 68),
    U32(OsmWalkSpot, spot_id, 0),
    U32(OsmWalkSpot, spot_kind, 4),
    U32(OsmWalkSpot, room_id, 8),
    U32(OsmWalkSpot, part_id, 12),
    F32(OsmWalkSpot, pos, 16),
    F32(OsmWalkSpot, facing, 28),
    U32(OsmWalkSpot, posture, 40),
    U32(OsmWalkSpot, occupied, 44),
    F32(OsmWalkSpot, gravity_up, 48),
    U32(OsmWalkSpot, berth_type, 60),
    U32(OsmWalkSpot, flags, 64),

    SIZE(OsmRosterEntry, 148),
    U32(OsmRosterEntry, berth_id, 0),
    U32(OsmRosterEntry, occ_id, 4),
    TEXT(OsmRosterEntry, occ_name, 8),
    U32(OsmRosterEntry, berth_type, 72),
    U32(OsmRosterEntry, role, 76),
    TEXT(OsmRosterEntry, species_key, 80),
    U32(OsmRosterEntry, flags, 144),

    SIZE(OsmCityInfo, 200),
    U32(OsmCityInfo, size, 0),
    U32(OsmCityInfo, settlement_kind, 4),
    U32(OsmCityInfo, capitol_id, 8),
    U32(OsmCityInfo, empire_id, 12),
    TEXT(OsmCityInfo, name, 16),
    TEXT(OsmCityInfo, resident_species, 80),
    U32(OsmCityInfo, residents, 144),
    U32(OsmCityInfo, employed, 148),
    U32(OsmCityInfo, has_morale, 152),
    F32(OsmCityInfo, morale_x100, 156),
    U32(OsmCityInfo, has_air, 160),
    U32(OsmCityInfo, power_short, 164),
    F32(OsmCityInfo, sun_elev_rad, 168),
    F32(OsmCityInfo, sun_level, 172),
    U32(OsmCityInfo, wx_condition, 176),
    U32(OsmCityInfo, hazard_kind, 180),
    F32(OsmCityInfo, wind_fps, 184),
    U32(OsmCityInfo, flags, 196),

    SIZE(OsmBuildingInfo, 340),
    U32(OsmBuildingInfo, handle, 0),
    U32(OsmBuildingInfo, industry_type, 4),
    U32(OsmBuildingInfo, capitol_id, 8),
    U32(OsmBuildingInfo, empire_id, 12),
    U32(OsmBuildingInfo, platform_id, 16),
    U32(OsmBuildingInfo, enclosure_id, 20),
    U32(OsmBuildingInfo, is_military, 24),
    U32(OsmBuildingInfo, is_undersea, 28),
    U32(OsmBuildingInfo, design_loaded, 32),
    U32(OsmBuildingInfo, under_construction, 36),
    U32(OsmBuildingInfo, residents, 40),
    U32(OsmBuildingInfo, workers, 44),
    F32(OsmBuildingInfo, transform, 48),
    F32(OsmBuildingInfo, site_min, 96),
    F32(OsmBuildingInfo, site_max, 108),
    F32(OsmBuildingInfo, hull_min, 120),
    F32(OsmBuildingInfo, hull_max, 132),
    U32(OsmBuildingInfo, entrance_count, 144),
    F32(OsmBuildingInfo, entrances, 148),

    SIZE(OsmRoadSegment, 44),
    U32(OsmRoadSegment, road_type, 0),
    U32(OsmRoadSegment, flags, 4),
    F32(OsmRoadSegment, width_ft, 8),
    F32(OsmRoadSegment, start_alt_msl, 12),
    F32(OsmRoadSegment, end_alt_msl, 16),
    F32(OsmRoadSegment, start_xyz, 20),
    F32(OsmRoadSegment, end_xyz, 32),

    SIZE(OsmFenceSegment, 36),
    U32(OsmFenceSegment, platform_id, 0),
    U32(OsmFenceSegment, enclosure_id, 4),
    F32(OsmFenceSegment, height_ft, 8),
    F32(OsmFenceSegment, start_xyz, 12),
    F32(OsmFenceSegment, end_xyz, 24),

    SIZE(OsmSurfaceSample, 88),
    U32(OsmSurfaceSample, size, 0),
    U32(OsmSurfaceSample, has_surface, 4),
    U32(OsmSurfaceSample, surface_kind, 8),
    U32(OsmSurfaceSample, pavement_type, 12),
    U32(OsmSurfaceSample, platform_id, 16),
    F32(OsmSurfaceSample, alt_msl, 20),
    F32(OsmSurfaceSample, sea_depth_ft, 24),
    F32(OsmSurfaceSample, surface_xyz, 28),
    F32(OsmSurfaceSample, normal, 40),
    F32(OsmSurfaceSample, north, 52),
    F32(OsmSurfaceSample, east, 64),
    F32(OsmSurfaceSample, up, 76),

    SIZE(OsmWorldFrame, 56),
    U32(OsmWorldFrame, size, 0),
    U32(OsmWorldFrame, world_id, 4),
    U32(OsmWorldFrame, world_kind, 8),
    F32(OsmWorldFrame, radius_ft, 12),
    F32(OsmWorldFrame, utc_s, 16),
    F32(OsmWorldFrame, sun_phase, 20),
    U32(OsmWorldFrame, in_enclosure, 24),
    F32(OsmWorldFrame, ambient_rgb, 28),
    F32(OsmWorldFrame, fog_density, 40),
    F32(OsmWorldFrame, fog_rgb, 44),

    SIZE(OsmServerActor, 116),
    U32(OsmServerActor, atom_id, 0),
    U32(OsmServerActor, parent_kind, 4),
    U32(OsmServerActor, parent_handle, 8),
    F32(OsmServerActor, pos, 12),
    F32(OsmServerActor, yaw, 24),
    F32(OsmServerActor, speed, 28),
    U32(OsmServerActor, npc_role, 32),
    U32(OsmServerActor, station_id, 36),
    U32(OsmServerActor, posture, 40),
    TEXT(OsmServerActor, species_key, 44),
    U32(OsmServerActor, chroma, 108),
    U32(OsmServerActor, flags, 112),

    SIZE(OsmActorCue, 156),
    U32(OsmActorCue, flags, 0),
    TEXT(OsmActorCue, bubble_text, 4),
    F32(OsmActorCue, bubble_duration_s, 132),
    F32(OsmActorCue, glance_dir, 136),
    U32(OsmActorCue, has_glance, 148),
    U32(OsmActorCue, idle_hint, 152),

    SIZE(OsmPlayerView, 116),
    U32(OsmPlayerView, size, 0),
    U32(OsmPlayerView, parent_kind, 4),
    U32(OsmPlayerView, parent_handle, 8),
    F32(OsmPlayerView, pos, 12),
    F32(OsmPlayerView, eye, 24),
    F32(OsmPlayerView, look, 36),
    TEXT(OsmPlayerView, room_name, 48),
    U32(OsmPlayerView, flags, 112),

    SIZE(OsmDialogueCard, 656),
    U32(OsmDialogueCard, size, 0),
    U32(OsmDialogueCard, actor_id, 4),
    TEXT(OsmDialogueCard, speaker, 8),
    TEXT(OsmDialogueCard, subtitle, 72),
    TEXT(OsmDialogueCard, body, 136),
    U32(OsmDialogueCard, choice_count, 392),
    TEXT(OsmDialogueCard, choices, 396),
    U32(OsmDialogueCard, flags, 652),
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
    // Check 1.0/1.1/1.2 prefix boundaries and API 1.3 function table sizes.
    if (offsetof(OsmHost, log) != 8 + sizeof(void*) || offsetof(OsmHost, ship_pace) != 8 + 26 * sizeof(void*) ||
        offsetof(OsmHost, rooms) != 8 + 52 * sizeof(void*) ||
        offsetof(OsmHost, archetype_from_species) != 8 + 70 * sizeof(void*) ||
        sizeof(OsmHost) != 8 + 104 * sizeof(void*) ||
        offsetof(OsmMod, ship_draw) != 8 + 6 * sizeof(void*) ||
        offsetof(OsmMod, world_tick) != 8 + 7 * sizeof(void*) ||
        offsetof(OsmMod, building_draw) != 8 + 8 * sizeof(void*) ||
        sizeof(OsmMod) != 8 + 9 * sizeof(void*)) {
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
    std::printf(wrong ? "api_layout: %d wrong\n" : "api_layout: %d wrong, all as in version 1.3\n", wrong);
    return wrong != 0;
}
