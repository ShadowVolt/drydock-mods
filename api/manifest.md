# A mod's folder (API 1.3)

A mod or asset pack is a folder with these files. Its name is its `id`.

| File | |
|---|---|
| `mod.json` | What the mod or pack is, what it uses, its options, its files |
| `mod.sig` | The signature of `mod.json`. An unsigned mod or pack has none |
| the portable WebAssembly module | WebAssembly, `wasm` or `preview` in `mod.json` (`null` for `"kind": "assets"` or native-only/mixin mods). Default runtime for non-mixin code mods in both the OpenShores hook and Drydock Preview |
| the library for Windows | A DLL, `native` in `mod.json` (`null` for `"kind": "assets"` or WASM-only non-mixin mods; required on Windows for `"mixins"`) |
| the library for Linux | A shared object, `native_linux` in `mod.json` (optional / `null`; required on Linux for `"mixins"`) |

`mod.json` is UTF-8, at most 256 KB. `manifest.schema.json` beside this page defines the schema used before signing. A host ignores unknown fields.

## mod.json

```json
{
  "id": "radar",
  "tag_id": "dd",
  "name": "3D Radar",
  "description": "Shows the ship's contacts over a level face.",
  "version": "1.0.0",
  "api": [1, 2],
  "kind": "mod",
  "displays": [{ "kind": "sensmap", "hologram": true }],
  "uses": ["ship", "contacts", "holograms"],
  "native": "radar.dll",
  "native_linux": "radar.so",
  "preview": "radar.wasm",
  "options": [
    { "id": "names", "name": "Names", "type": "choice", "default": "on", "choices": [{ "value": "on", "name": "On" }, { "value": "off", "name": "Off" }] },
    { "id": "music-dir", "name": "Music Folder", "type": "folder" },
    { "id": "voice-pack", "name": "Voice Pack", "type": "pack-ref", "pack_type": "voice" }
  ],
  "mixins": [],
  "files": { "radar.dll": "<sha256>", "radar.so": "<sha256>", "radar.wasm": "<sha256>" }
}
```

| Field | |
|---|---|
| `id` | 2 to 40 lower-case letters, digits and hyphens, a letter first. For `"pack_type": "models"` and `"pack_type": "displays"`, hyphens are forbidden (`^[a-z][a-z0-9]{1,39}$`). The tokens `anim`, `light`, `model`, `x`, and `sys` are reserved and forbidden as display pack IDs and `tag_id` values (`"sys"` is also forbidden as a top-level `id`). |
| `tag_id` | Optional (API 1.2): short non-hyphenated display tag identifier (`^[a-z][a-z0-9]{1,15}$`, excluding `anim`, `light`, `model`, `x`, `sys`) used in `#osm1-<tag-id>-<kind>` tags (for example `"dd"` for `kit/displays`). |
| `name`, `description` | For people: up to 60 and 400 characters |
| `version` | Semver `major.minor.patch` |
| `api` | The version of `osm.h` it was built with, major and minor (currently `[1, 3]`). A host that is older leaves the mod off |
| `kind` | Optional: `"mod"` (default when omitted) or `"assets"` (data-only pack: `native: null`, `native_linux: null`/omitted, `preview: null`, `uses: []`; cannot declare `objects` or `behaviors`) |
| `default_enabled` | Optional (API 1.3): boolean, defaults to `true`. When `false`, the mod is opt-in and enabled iff its `id` is listed in `mods.json`'s `on[]` and not in `off[]`. |
| `pack_type` | Optional (for `"kind": "assets"`): `"voice"`, `"klaxon"`, `"models"`, `"displays"`, or `"npc"`. Hyphens are forbidden only for `"models"` and `"displays"` (which appear inside `#osm1-<pack>-<id>` tags); `"npc"` packs allow hyphens like `"voice"` and `"klaxon"`. |
| `displays` | Display kinds provided by a code mod. `kind`: 1 to 31 lower-case letters. `hologram`: over a level face, not on the face |
| `objects` | Optional (for `"kind": "mod"`, max 64): declarative placeable objects exposed in Drydock's Furnish shelf, `Add` menu, Outliner, Inspector, and viewport overlays (below) |
| `behaviors` | Optional (for `"kind": "mod"`, max 64): declarative attachable behaviors exposed in Drydock's Inspector, `Moving Parts`, `Surface`, Outliner, and viewport overlays (below) |
| `uses` | Which parts of the API the mod calls (below). Calls outside `uses` do nothing |
| `native` | Windows DLL filename, or `null` for asset packs and WASM-only non-mixin code mods |
| `native_linux` | Optional Linux x86_64 `.so` filename, or `null` (covered by `files` and `mod.sig`) |
| `wasm` | Optional portable WebAssembly filename (`.wasm`), preferred over `preview` by both the OpenShores hook and Drydock Preview (`null` for asset packs or native-only mods) |
| `preview` | WebAssembly filename for Preview and the hook when `wasm` is omitted, or `null` (key remains required in `mod.json`). Non-mixin code mods must declare at least one of `wasm`, `preview`, `native`, or `native_linux`; mixin mods (`"uses": ["mixins"]`) must declare `native` and/or `native_linux` |
| `options` | Player-selectable options (max 32). Supports three types: `"choice"` (default when `type` is omitted; `default` is one of `choices`' values), `"folder"` (read-only sandboxed user folder; `osm_option` returns `"1"` if configured or `""` if unset, never leaking the OS path), and `"pack-ref"` (references an installed pack of `pack_type`, optional `default` pack `id`). |
| `mixins` | Engine functions hooked by a native mod (below) |
| `files` | Every file in the folder except `mod.json` and `mod.sig`, mapped to its lowercase 64-hex SHA-256 |

### Uses

| Word | Calls |
|---|---|
| `ship` | `osm_ship_state`, `osm_systems`, `osm_stations`, `osm_rooms`, `osm_repair_needs` |
| `shape` | `osm_ship_triangles` |
| `contacts` | `osm_contacts`, `osm_contacts_source` |
| `events` | `osm_event` is called. Contact events need `contacts` too |
| `panels` | `osm_panel_...` |
| `holograms` | `osm_scene_...` |
| `mixins` | `osm_native.h` |
| `audio` | `osm_sound_load`, `osm_sound_play`, `osm_sound_stop`, `osm_sound_set`, `osm_sound_free`, `osm_audio_mute_stock_alert`, `osm_sound_playing` |
| `effects` | `osm_ship_draw` callback, `osm_ship_pace`, `osm_particles_emit`, `osm_ship_scene_...` |
| `lights` | `osm_light_set`, `osm_light_clear`, `osm_room_light_scale` |
| `parts` | `osm_parts_tagged`, `osm_part_hide`, `osm_part_mesh_of`, `osm_mesh_create`, `osm_mesh_free`, `osm_draw_mesh` |
| `packs` | `osm_pack_list`, `osm_pack_file` (read-only access to installed signed `"assets"` packs) |
| `view` | `osm_panel_view` (API 1.2 offscreen live viewscreen request) |
| `starmap` | `osm_map_version`, `osm_map_stars`, `osm_map_lanes`, `osm_map_route`, `osm_map_here`, `osm_map_galaxy` (API 1.2) |
| `combat` | `osm_shots`, `osm_weapons` (API 1.2) |
| `music` | `osm_music_play`, `osm_music_stop` (API 1.2) |
| `files` | `osm_files`, `osm_file_read` (API 1.2 read-only sandboxed folder access) |
| `actors` | API 1.3: `osm_archetype_*`, `osm_clip_load`, `osm_actors_submit`, `osm_server_actors`, `osm_server_actor_cue`, `osm_server_walker_mode` |
| `world` | API 1.3: `osm_ship_walk_*`, `osm_ship_floor_sample`, `osm_ship_roster`, `osm_empire_person_name`, `osm_city_*`, `osm_world_*`, `osm_building_walk_*`, `osm_building_parts_tagged` |
| `ui` | API 1.3: `osm_player_view`, `osm_speech_bubble`, `osm_ui_prompt`, `osm_ui_card_open`, `osm_ui_card_close`, and `OSM_EVENT_INTERACT` / `OSM_EVENT_UI_CHOICE` dispatch (even without `"events"`) |
| `storage` | API 1.3: `osm_store_get`, `osm_store_set`, `osm_store_del`, `osm_store_list` (sandboxed persistent KV storage: 512 KB/key, 8 MB/mod, 1024 keys/mod) |

`osm_ship_draw` and `osm_ship_pace` are enabled for mods holding any of `effects`, `actors`, `world`, `ui`, or `storage`. `OSM_EVENT_INTERACT` and `OSM_EVENT_UI_CHOICE` dispatch to mods holding `ui` even without `events`; ship/combat/contact events still require `events` / `combat` / `contacts`.

`osm_log`, `osm_aboard`, `osm_ship_aboard`, `osm_where`, `osm_viewer`, `osm_option`, `osm_pace`, and `osm_image_decode` are available to every mod.

### API 1.3 Struct Notes

- `OsmShipState.ship_structure` (`uint32_t`, offset `520`) records the vessel class enum (`0=Hull`, `1=Starship`, `2=Spaceship`, `4=Station`). It is distinct from `float structure` at offset `20` (normalized hull integrity `0..1`).

### Image Decoding & Group Capacity (API 1.1)

- `osm_image_decode(const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h, uint8_t* out_rgba, uint32_t max_bytes)` decodes a PNG image into RGBA8 pixels. Returns `1` on success, `0` on invalid, corrupt, or oversized PNGs or when `w * h * 4 > max_bytes`. Hard cap: `2048 x 2048` / `16777216` bytes RGBA. Passing `out_rgba == NULL` queries dimensions only (still validates PNG and caps). In Preview WASM builds, the import lives in module `"osm"` (`osm_image_decode`).
- `OsmTaggedPart.group` is `char group[128]` (127 UTF-8 bytes + NUL, struct size `164` bytes, `group` at offset `36`). Hosts always truncate on a UTF-8 code-point boundary.

### Declarative `objects[]` and `behaviors[]`

A `"kind": "mod"` manifest may declare up to 64 `objects[]` (freshly placeable objects) and up to 64 `behaviors[]` (attachable to existing `Mesh`/`Hull` parts). Drydock builds placement controls, viewport gizmos, Outliner identity, and Inspector cards directly from these entries.

```json
{
  "id": "steam-vent",
  "name": "Steam Vent",
  "description": "Emits periodic steam jets in engineering rooms.",
  "category": "effects",
  "icon": "flame",
  "placement": "surface",
  "default_size_ft": [1.0, 1.0, 0.25],
  "fallback": "box",
  "gizmo": { "kind": "cone", "color": "aaccee", "range_param": "reach", "angle_deg": 25 },
  "tag": {
    "family": "custom",
    "prefix": "#osm1-x-myfx-steam",
    "format": "#osm1-x-myfx-steam-r{reach}-t{trigger}"
  },
  "params": [
    { "id": "reach", "name": "Jet Reach", "type": "range", "min": 1, "max": 30, "step": 1, "default": 8, "unit": "ft", "scale": 1 },
    { "id": "trigger", "name": "Trigger", "type": "trigger", "default": "pwr" }
  ]
}
```

| Field | |
|---|---|
| `id` | `^[a-z][a-z0-9-]{0,31}$` (unique across `objects` and `behaviors` in the mod) |
| `name`, `description` | 1–60 and 1–240 characters |
| `category` | `"displays"`, `"motion"`, `"lights"`, `"models"`, `"audio"`, `"effects"`, or `"utility"` |
| `icon` | `"display"`, `"hologram"`, `"motion"`, `"light"`, `"model"`, `"audio"`, `"particle"`, `"flame"`, `"trigger"`, `"marker"`, `"zone"`, or `"wrench"` |
| `placement` | Required on `objects[]`, optional on `behaviors[]`: `"wall"`, `"floor"`, `"surface"`, or `"point"` |
| `attach_filter` | Optional on `behaviors[]`: `"any"`, `"flat-quad"`, or `"level-quad"` |
| `default_size_ft` | Optional `[w, l, h]` in feet (`0.1`..`100` each) |
| `fallback` | Optional vanilla `Mesh` geometry for fresh placement: `"panel"`, `"hologram"`, `"box"`, `"fixture"`, or `"model-bounds"` |
| `runtime_hidden` | Optional (API 1.3, `objects[]` only): boolean; when `true`, hides the authoring marker box at runtime outside the 64-part animation cap |
| `gizmo` | `{ "kind": "panel" \| "hologram" \| "motion" \| "light" \| "model" }`, `{ "kind": "sphere", "color"?, "range_param"? }`, `{ "kind": "cone", "color"?, "range_param"?, "angle_deg"? }`, `{ "kind": "pin", "color"? }`, or `{ "kind": "box", "color"?, "size_param"? }` |
| `tag` | `{ "family": "display" \| "anim" \| "light" \| "model" \| "custom", "prefix", "format" }`. For `"custom"`, `prefix` and `format` **must** start with `#osm1-x-<mod.id>-` (validated against the manifest's own `id` by `osm-sdk validate` and Drydock) |
| `params` | Optional, max 16 entries per object/behavior. `id` matches `^[a-z][a-z0-9_-]{0,23}$`, `name` 1–40 chars, optional `description` 1–160 chars. Types: `"choice"` (`choices`, `default`), `"number"` / `"range"` (`min`, `max`, `step`, `default`, optional `unit`: `"ft"`\|`"deg"`\|`"deg/s"`\|`"Hz"`\|`"%"`\|`"s"`, optional `scale`), `"color"` (6-hex `default`), `"toggle"` (bool `default`, optional `on_token`), `"axis"` (`"x"`\|`"y"`\|`"z"`), `"trigger"` (`"always"`\|`"pwr"`\|`"ftl"`\|`"alert"`\|`"gear"`\|`"seat"`\|`"dmg"`), `"text"` (max 32 chars, no whitespace), `"pack-ref"` (`pack_type`: `"voice"`\|`"klaxon"`\|`"models"`\|`"displays"`\|`"npc"`, optional `default`) |

### Asset Pack Schemas

- `voice.schema.json`: `voice.json` mapping canonical event IDs to arrays of WAV/OGG clip filenames (4 MB/clip, 32 MB/pack).
- `klaxon.schema.json`: `klaxon.json` mapping alert klaxon event IDs (`klaxon_red`, `klaxon_yellow`, `klaxon_chime`, etc.) to WAV/OGG clip filenames (4 MB/clip, 32 MB/pack).
- `models.schema.json`: `models.json` defining static or skeletal (`.osmm` v2) multi-piece rigged 3D part assemblies (max 64 rigs, max 64 nodes/rig, 200,000 tris / 32 MB unpacked cap; optional `rig_version`, `joints_max: 64`, `clips`). Rig IDs must match `^[a-z][a-z0-9_]{0,31}$` (no hyphens).
- `npc.schema.json`: `npc-pack.json` defining community `"npc"` expansion packs (`id`, `name`, `version`, optional `priority`, `merge_mode`, `species`, `cultures`, `dialogue_files`, `name_pools`, `outfits`, `clips`, `rigs`, `props`, `audio`).
- `api/osma.md`: `.osma` keyframed skeletal animation format (`"OSMA"` magic, version `1`, `joint_mode` `0` canonical `DpBody` or `1` named `.osmm` v2 joints).

### `.osmm` v2 Skeletal Rig Format (API 1.3)

Backward-compatible binary extension of `.osmm` v1 (all integers little-endian, SoA vertex streams matching v1):

| Offset | Type | Field | Notes |
|---:|---|---|---|
| `0` | `char[4]` | `magic` | ASCII `"OSMM"` |
| `4` | `uint32` | `version` | `1` (static) or `2` (skeletal) |
| `8` | `uint32` | `vertex_count` | Number of vertices (`>= 1`) |
| `12` | `uint32` | `index_count` | Triangle index count (`>= 3`, multiple of 3) |
| `16` | `uint32` | `joint_count` | v2 only: `1..64` joints |
| `20` | `uint32` | `clip_count` | v2 only: count of NUL-terminated clip name entries |
| `24` | `float32[]` | `positions` | SoA `3 * vertex_count` floats |
| — | `float32[]` | `normals` | SoA `3 * vertex_count` floats |
| — | `float32[]` | `uvs` | SoA `2 * vertex_count` floats |
| — | `uint32[]` | `indices` | `index_count` triangle indices |
| — | `uint8[4][]` | `bone_idx` | v2 only: `4 * vertex_count` joint indices (`< joint_count`) |
| — | `uint8[4][]` | `bone_wt` | v2 only: `4 * vertex_count` normalized weights summing strictly to `255` per vertex |
| — | `Joint[]` | `joints` | v2 only: `joint_count` records of `char name[32]` + `int16 parent_index` (`-1` root) + `int16 reserved` + `float32 inv_bind[12]` (row-major 3x4) + `float32 rest_pos[3]` + `float32 rest_rot[4]` + `float32 rest_scale[3]` (`124` bytes/joint) |
| — | `char[]` | `clip_names` | v2 only: `clip_count` NUL-terminated UTF-8 clip names matching `.osma` animations |

Caps: `<= 64` joints, `<= 50,000` triangles per skeletal rig, `<= 200,000` triangles per pack, `<= 4 MB` per file, `<= 32 MB` per pack.

### Persistent Storage (`osm_store_*`, API 1.3)

- OpenShores host: `<hookDir>/storage/<mod.id>/`
- Drydock Preview host: `<userData>/mod-storage/<mod.id>/`
- Keys match `^[A-Za-z0-9_.:-]{1,96}$` (flat, no path separators, no `..`).
- Limits: `512 KB` max per key, `8 MB` max total per mod, `1024` max keys per mod.

### Frozen Flat Runtime Asset Filenames (39 files, zero subdirectories)

`outfit_civilian.png`, `outfit_uniform.png`, `outfit_workwear.png`, `outfit_civilian_mask.png`, `outfit_uniform_mask.png`, `outfit_workwear_mask.png`, `anim_idle.osma`, `anim_walk.osma`, `anim_run.osma`, `anim_sit.osma`, `anim_sit_eat.osma`, `anim_work_console.osma`, `anim_work_kneel.osma`, `anim_talk_gesture.osma`, `anim_talk_nod.osma`, `anim_salute.osma`, `anim_brace.osma`, `anim_sleep.osma`, `anim_carry.osma`, `anim_cower.osma`, `prop_datapad.osmm`, `prop_datapad.png`, `prop_mug.osmm`, `prop_mug.png`, `prop_wrench.osmm`, `prop_wrench.png`, `prop_crate.osmm`, `prop_crate.png`, `rig_service_droid.osmm`, `rig_service_droid.png`, `audio_murmur_ship.wav`, `audio_murmur_cantina.wav`, `audio_murmur_plaza.wav`, `audio_chatter_a.wav`, `audio_chatter_b.wav`, `audio_chatter_c.wav`, `audio_step_metal.wav`, `audio_step_stone.wav`, `retarget.json`.

The `vacsuit` and `armor` outfit slots default to vanilla OpenShores suit textures (`VacSuit.png`+`Vac<0..7>Helmet.png` / `PAMetal.png`+`PA<0..7>Helmet0.png`) and remain optional third-party `"npc"` pack overrides in `npc.schema.json`.
- `displays.schema.json`: `displays.json` defining declarative data-only screens and holograms (`displays[]`, 1..32). Each entry has `kind` (`^[a-z][a-z0-9_]{0,31}$`, no hyphens), `name` (1–60 chars), `hologram` (bool), `background` (6-hex), `looks[]` (1..16 theme palettes with `id`, `name`, `bg`, `primary`, `accent`, `warn`, `crit`, `text`, and optional high-contrast `h` variant), `widgets[]` (1..64 normalized `[0..1]` widgets: `rect`, `label`, `bar`, `alert_banner`, `system_list`, `shield_ring`, `image` PNG decoded via `osm_image_decode`), and optional `projection` (`height_ft`, `spin_dps`, `opacity`, `tilt_deg`). Label widgets support telemetry placeholders: `{hull_pct}`, `{shield_pct}`, `{alert}`, `{ftl}`, `{power}`, `{fuel}`, and `{capacitor}`.
- `index.schema.json`: curated GitHub catalog verified with `index.sig` (P-256), with platform-keyed `hooks.win32` (PE `TimeDateStamp`s) and `hooks.linux` (ELF `NT_GNU_BUILD_ID`s).

### `.SoH` Bundled Pack Chunk (`DRMODPK\x1a`)

Drydock keeps the existing `DRYDOCK\x1a` v1 companion JSON block unchanged (storing only lightweight `modPacks` metadata references `{id, version, sha256, url}`). Optional compressed signed packs (capped at 25 MB total per `.SoH`) live in a separate trailing binary chunk immediately after the v1 companion block's CRC-32: `DRMODPK\x1a` + version `1` + flags + length + entry table + pack archives + CRC-32. Older Drydock versions ignore trailing bytes safely. Drydock never auto-runs or auto-installs bundled packs without user confirmation and signature verification.

### Mixins

```json
{ "function": "_ZN4DaSc17SetAlertConditionEN5AuDef15ALERT_CONDITIONE", "fingerprints": ["<sha256>"], "order": 100, "alone": false }
```

| Field | |
|---|---|
| `function` | Exact symbol name in the game's symbol table |
| `fingerprints` | Code SHA-256 per verified game build (`node tools/fingerprint.mjs <exe> <function>`) |
| `order` | Lowest runs first; ties break alphabetically by mod id |
| `alone` | Cannot share the function with another mod |

## mod.sig

One line: the base64 of 64 bytes, an ECDSA signature on curve P-256 over the SHA-256 of `mod.json` bytes (r then s, 32 bytes each, big-endian). `tools/sign.mjs` produces it.

A mod or pack is **signed** when the signature matches any trusted collaborator P-256 key (`drydock-official` or `crazykristi drydock mods`) and every file in `files` matches its SHA-256; **not signed** without `mod.sig`; and **broken** otherwise. Broken mods/packs never load. Unsigned mods/packs run in Preview and on RFC1918 allowlisted local servers only.

# Tags (API 1.2 / 1.3)

A part's group name can carry whitespace-separated tags from independent families: `display`, `anim`, `light`, `model`, and the reserved custom namespace `x`. Total `PartHeader.group` / `OsmTaggedPart.group` budget is **127 UTF-8 bytes** (+ NUL in `char group[128]`). When authoring parts for the game's own editor UI, keep display/group names within the **30-character** editor name limit where compatibility with in-game renaming is required.

## Display tags

```
#osd1-<kind>[-<look>[h]][-z<size>][-up]
#osd2-<kind>[-<look>[h]][-z<size>][-f<height>][-holo][-up]
#osm1-<pack-or-tag-id>-<kind>[-<look>[h]][-z<size>][-f<height>][-holo][-up]
```

- `#osd1-` is **frozen** at API 1.0/1.1 grammar: `-f<height>` and `-holo` are rejected on `#osd1-` tokens.
- `#osd2-` and `#osm1-` support the shared API 1.2 grammar:
  - `kind`: lower-case letters (or `^[a-z][a-z0-9_]{0,31}$` for `displays.json` packs).
  - `look`: 1 or 2 digits with optional `h`.
  - `size`: `-z<2-3 digits>` in hundredths (min 10).
  - `-f<2-3 digits>`: hologram raise height in tenths of a foot (`1`..`999`, e.g. `-f45` = `4.5` ft; populated in `OsmDisplayInfo.raise_ft`).
  - `-holo`: explicit hologram flag (populated in `OsmDisplayInfo.holo`).
  - `up`: rising plate in floor or table.
- Optional modifier order is strict: `[-<look>[h]][-z<size>][-f<height>][-holo][-up]`.
- `anim`, `light`, `model`, `x`, and `sys` are reserved tokens and cannot be used as display `<pack>` IDs or `tag_id` values.
- A code mod declaring `"tag_id": "dd"` (such as `kit/displays`) accepts `#osm1-dd-<kind>`, legacy `#osm1-displays-<kind>`, `#osd2-<kind>`, and `#osd1-<kind>`.
- Within the `display` family, API 1.0's first-display-token rule applies. When multiple mods provide the same display kind, `mods.json` `display_owners` selects the owning mod.
- The display's face is the tagged part as a whole when that is one flat rectangle. Otherwise, if only some of its triangles have a paint colour, the ones without (a texture alone is not paint) are the face, so a screen can be one piece with its painted frame, housing, or foot. Paint everything but the screen: an unpainted back would be taken as the face.

## Animated 3D part tags

```
#osm1-anim-<motion>[-<axis>][-s<speed>][-r<range>][-t<trigger>][-p<pivot>]
```

| Token | Values / Units | Default |
|---|---|---|
| `motion` | `spin`, `slide`, `hinge`, `bob`, `pulse` | required |
| `axis` | `x`, `y`, `z` | `z` |
| `-s<speed>` | unsigned integer in **tenths** (see exact unit table below) | `s10` (`1.0`) |
| `-r<range>` | unsigned integer in **tenths** (`r10` = `1.0`): degrees for `hinge`, feet for `slide`/`bob`, percent for `pulse` | `r10` (`1.0`) |
| `-t<trigger>` | `always`, `pwr`, `ftl`, `alert`, `gear`, `seat`, `dmg` | `always` |
| `-p<pivot>` | `c` (bounds center), `lo` (min end along axis), `hi` (max end along axis) | `c` |

### Exact `#osm1-anim-...` Numeric Unit Table

| Motion | `-s<speed>` unit (integer tenths) | `-r<range>` unit (integer tenths) |
|---|---|---|
| `spin` | `speed = s / 10.0` revolutions × 10 deg/s (`s10` = `10.0` deg/s, `s90` = `90.0` deg/s; exact `1.0` deg/s per integer tick) | unused (continuous 360°) |
| `slide` | `speed = s / 10.0` cycles/s (`s10` = `1.0` Hz) | `range = r / 10.0` feet (`r20` = `2.0` ft travel) |
| `hinge` | `speed = s / 10.0` cycles/s (`s10` = `1.0` Hz) | `range = r / 10.0` degrees (`r900` = `90.0`° swing) |
| `bob` | `speed = s / 10.0` cycles/s (`s10` = `1.0` Hz) | `range = r / 10.0` feet (`r5` = `0.5` ft amplitude) |
| `pulse` | `speed = s / 10.0` cycles/s (`s10` = `1.0` Hz) | `range = r / 10.0` percent (`r150` = `15.0%` scale) |

All speed and range tokens are non-negative integers with at least 1 digit (`0`..`9999`).

## Dynamic light tags

```
#osm1-light-<hexrgb>[-r<range_ft>][-b<behavior>][-c<cone_deg>]
```

| Token | Values / Units | Default |
|---|---|---|
| `<hexrgb>` | 6 lowercase/uppercase hex digits (`ff4422`) | required |
| `-r<range_ft>` | integer feet (`1`..`500`) | `20` |
| `-b<behavior>` | `on`, `pulse`, `flicker`, `alert`, `pwr`, `ftl`, `dmg` | `on` |
| `-c<cone_deg>` | optional spot cone half-angle in integer degrees (`1`..`89`); omitted for omnidirectional point light | omitted (point) |

## Custom model rig tags

```
#osm1-model-<pack>-<id>[-t<trigger>]
```

- `<pack>`: `"models"` pack ID (no hyphens: `^[a-z][a-z0-9]{1,39}$`).
- `<id>`: rig ID inside the pack's `models.json` (no hyphens: `^[a-z][a-z0-9_]{0,31}$`).
- `-t<trigger>`: `always`, `pwr`, `ftl`, `alert`, `gear`, `seat`, `dmg` (default `always`).

## Reserved custom namespace (`#osm1-x-`) and system markers

```
#osm1-x-<mod.id>-<suffix...>
#osm1-x-sys-<key>
```

- All custom `objects[]`/`behaviors[]` tags **must** start with `#osm1-x-<mod.id>-` so display-pack parsers statically skip them without tripping `displaySeen` or refusing the part as an unknown display pack.
- Ship system markers use `#osm1-x-sys-<key>` on tiny (`0.25 ft`) `BIT_HIDE` `Mesh` parts for the 9 canonical keys: `power`, `shields`, `capacitor`, `maneuver`, `sensors`, `life_support`, `fuel`, `hold`, `ftl`.
- Ship NPC crew override markers use `#osm1-x-immersive-npcs-crew-n<count>` (`0`..`120`, e.g., `#osm1-x-immersive-npcs-crew-n24` or `#osm1-x-immersive-npcs-crew-n0`) on a `BIT_HIDE` `Mesh` part, authored via Drydock's **Ship Properties › NPC Crew** control.

## Independent Tag-Family Parsing

Parsers scan whitespace-separated `#osd` / `#osm` tokens independently for each family (`display`, `anim`, `light`, `model`, and `x`). A malformed token in `anim`, `light`, `model`, or `x` is ignored for that family only and never blocks a valid display tag (or another family's tag) on the same part. Within the `display` family, API 1.0's rule stands: the first display token wins, and a malformed display token refuses later display tokens. Trailing punctuation (`,`, `;`, `)`) is trimmed before matching. `cases/tags.json` has examples.

# Events (API 1.3)

Events come from two copies of a ship's data, one after the other. A thing counts only where both copies know it (`has`). In this order:

1. **alert** (`1`): another alert.
2. **hit** (`2`): the structure fell, or any system did, or a shield side fell by more than 0.02 (or a new combat impact `AuEffect` arrived). One event, with structure lost, worst shield side, and in API 1.1 trailing `at[3]` (`OSM_HIT_HAS_AT`), `OSM_HIT_SHIELD`, and `severity` (`0..1`).
3. **side low** (`3`), `OSM_FRONT` to `OSM_BOTTOM`: from >= 0.25 to < 0.25 and > 0.
4. **side down** (`4`), in the same order: from > 0 to 0.
5. **system damaged** (`5`): less is left than before, and > 0.
6. **system lost** (`6`): from > 0 to 0.
7. **contact new** (`7`).
8. **contact gone** (`8`).
9. **landed** (`9`), **took off** (`10`), **FTL on** (`11`), **FTL off** (`12`).
10. **API 1.1 threshold/warning events**: **missile incoming** (`13`, strictly enemy missiles preferring `OSM_COMES_AT_US`), **hull threshold** (`14`: 75/50/25/10 — multi-threshold firing emits every crossed threshold in descending order), **system threshold** (`15`: 50/25/0 — multi-threshold firing emits every crossed threshold in descending order), **power low** (`16`), **fuel low** (`17`), **life support low** (`18`).
11. **API 1.2 combat & ship-state events**: **weapons fired** (`19`), **turrets fired** (`20`), **under fire** (`21`), **air lost** (`22`), **power lost** (`23`), **fire** (`24`), **shields up** (`25`), **shields off** (`26`).
12. **API 1.3 UI events**: **interact** (`27`), **UI choice** (`28`) — dispatched to mods holding `ui` even without `events`.

Events `19`–`20` require the player to be aboard and seated at a station; events `21`–`26` require the player to be aboard. A shield side counts only while shields are on in both copies. Contacts count only where both copies share the same non-zero source. The first copy of a ship makes no events. `cases/events.json` has examples.
