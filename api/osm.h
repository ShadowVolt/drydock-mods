// SPDX-License-Identifier: MIT
// The mod API, version 1.3. One header for a mod that runs in the game and in Drydock's Preview: C99 or C++,
// the same source for both.
//
// In one file of the mod, before the include:   #define OSM_MAIN
// Every mod defines the six functions under "The mod gives". One without displays writes OSM_NO_DISPLAYS, one
// that wants no events OSM_NO_EVENTS, in place of them. Optional callbacks are enabled by defining OSM_HAS_SHIP_DRAW,
// OSM_HAS_WORLD_TICK, or OSM_HAS_BUILDING_DRAW before including this header (or using OSM_NO_* helpers).
//
// Within a major version, nothing here changes or goes away. New calls come after the last, new fields at the end
// of their struct.
#ifndef OSM_H
#define OSM_H

#include <stddef.h>
#include <stdint.h>

#define OSM_API_MAJOR 1
#define OSM_API_MINOR 3
#define OSM_API_VERSION ((uint32_t)OSM_API_MAJOR << 16 | OSM_API_MINOR)

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- What it is about */

/* Handles. 0 is none. One is never given again for another ship or display while the mod runs. A handle whose ship
 * or display is gone does no harm: calls with it answer 0. */
typedef uint32_t OsmShip;
typedef uint32_t OsmDisplay;
typedef uint32_t OsmSound;
typedef uint32_t OsmMesh;
typedef uint32_t OsmBuilding;
typedef uint32_t OsmArchetype;
typedef uint32_t OsmClip;

/* In all structs: text is UTF-8 and ends with a 0, cut between two letters where it is too long. A share goes from 0
 * to 1. Feet are the game's feet. In a ship's frame x is starboard, y the bow and z up.
 * Data structs hold 4-byte numbers and fixed text only, so they lie the same in the game and in Preview. */

enum { OSM_GREEN = 0, OSM_YELLOW = 1, OSM_RED = 2 }; /* OsmShipState.alert */
enum { OSM_ALERT_RED = 1, OSM_ALERT_YELLOW = 2, OSM_ALERT_GREEN = 4 }; /* osm_audio_mute_stock_alert mask */

/* A shield's side. OsmShipState.shields has them in this order, from 0: shields[side - 1]. */
enum { OSM_FRONT = 1, OSM_BACK = 2, OSM_LEFT = 3, OSM_RIGHT = 4, OSM_TOP = 5, OSM_BOTTOM = 6 };

/* OsmShipState.on and .fitted */
enum {
  OSM_POWER_PLANT = 1,
  OSM_SHIELDS = 2,
  OSM_SENSORS = 4,
  OSM_DRIVE = 8,
  OSM_CLOAK = 16,
  OSM_MOORED = 32, /* never in `fitted` */
  OSM_LANDED = 64, /* never in `fitted` */
  OSM_FTL = 128,
  OSM_LIFE_SUPPORT = 256 /* API 1.2 */
};

/* OsmShipState.ftl_state */
enum {
  OSM_FTL_OFF = 0,
  OSM_FTL_CHARGING = 1,
  OSM_FTL_READY = 2,
  OSM_FTL_ENGAGED = 3,
  OSM_FTL_COOLING = 4
};

/* OsmShipState.has */
enum {
  OSM_HAS_ALERT = 1,
  OSM_HAS_ON = 2, /* `on` and `fitted` */
  OSM_HAS_STRUCTURE = 4,
  OSM_HAS_WORST_SYSTEM = 8,
  OSM_HAS_FUEL = 16,
  OSM_HAS_CAPACITOR = 32,
  OSM_HAS_SHIELDS = 64, /* all six */
  OSM_HAS_SENSOR_RANGE = 128,
  OSM_HAS_SPEED = 256,
  OSM_HAS_NAME = 512,
  OSM_HAS_DESIGN = 1024,
  /* API 1.1 */
  OSM_HAS_ATTITUDE = 2048,
  OSM_HAS_VELOCITY = 4096,
  OSM_HAS_ALTITUDE = 8192,
  OSM_HAS_FTL = 16384,
  OSM_HAS_TARGET = 32768,
  OSM_HAS_WEAPONS = 65536,
  OSM_TARGET_HAS_SHIELD = 131072,
  /* API 1.2 */
  OSM_HAS_THROTTLE = 262144,
  OSM_HAS_UNITS = 524288,
  OSM_HAS_PLACE = 1048576,
  OSM_HAS_FIRE = 2097152,
  /* API 1.3 */
  OSM_HAS_CREW_META = 4194304
};

/* API 1.3 frame kinds (osm_actors_submit, osm_sound_play_in, OsmServerActor.parent_kind, OsmPlayerView.parent_kind). */
enum {
  OSM_FRAME_SHIP = 1,
  OSM_FRAME_BUILDING = 2,
  OSM_FRAME_WORLD = 3
};

/* API 1.3 outfit kinds (OsmArchetypeDesc.outfit_kind). */
enum {
  OSM_OUTFIT_CIVILIAN = 0,
  OSM_OUTFIT_UNIFORM = 1,
  OSM_OUTFIT_VACSUIT = 2,
  OSM_OUTFIT_ARMOR = 3,
  OSM_OUTFIT_WORKWEAR = 4
};

/* API 1.3 canonical clip IDs (0..13). */
enum {
  OSM_CLIP_IDLE = 0,
  OSM_CLIP_WALK = 1,
  OSM_CLIP_RUN = 2,
  OSM_CLIP_SIT = 3,
  OSM_CLIP_SIT_EAT = 4,
  OSM_CLIP_WORK_CONSOLE = 5,
  OSM_CLIP_WORK_KNEEL = 6,
  OSM_CLIP_TALK_GESTURE = 7,
  OSM_CLIP_TALK_NOD = 8,
  OSM_CLIP_SALUTE = 9,
  OSM_CLIP_BRACE = 10,
  OSM_CLIP_SLEEP = 11,
  OSM_CLIP_CARRY = 12,
  OSM_CLIP_COWER = 13
};

/* API 1.3 ambient city-walker suppression modes (osm_server_walker_mode). */
enum {
  OSM_WALKERS_OFF = 0,
  OSM_WALKERS_TAKEOVER = 1,
  OSM_WALKERS_HIDE = 2
};

/* API 1.3 actor instance flags (OsmActorInstance.flags). */
enum {
  OSM_ACTOR_TALKING = 1,
  OSM_ACTOR_CAST_SHADOW = 2,
  OSM_ACTOR_INTERACTABLE = 4,
  OSM_ACTOR_NO_COLLIDE = 8,
  OSM_ACTOR_LOD_NEAR = 16,
  OSM_ACTOR_LOD_MID = 32,
  OSM_ACTOR_LOD_FAR = 64,
  OSM_ACTOR_TWO_SIDED = 128, /* custom rigs: seen from behind too, for all actors of an archetype alike */
  OSM_ACTOR_GLOW = 256       /* custom rigs: light[0..2] is added to the light around the actor */
};

/* API 1.3 server actor flags (OsmServerActor.flags). */
enum {
  OSM_SA_IS_PLAYER = 1,
  OSM_SA_IS_ALIVE = 2,
  OSM_SA_IN_COMBAT = 4,
  OSM_SA_SPEAKING = 8,
  OSM_SA_HAS_GEAR = 16,
  OSM_SA_AMBIENT_WALKER = 32
};

/* API 1.3 settlement kinds (OsmCityInfo.settlement_kind). */
enum {
  OSM_SETTLEMENT_CITY = 1,
  OSM_SETTLEMENT_MILITARY_BASE = 2,
  OSM_SETTLEMENT_OUTPOST = 3
};

/* API 1.3 world surface kinds (OsmSurfaceSample.surface_kind). */
enum {
  OSM_SURFACE_TERRAIN = 0,
  OSM_SURFACE_PAVEMENT = 1,
  OSM_SURFACE_ROAD_NET = 2,
  OSM_SURFACE_BRIDGE = 3,
  OSM_SURFACE_TUNNEL = 4,
  OSM_SURFACE_PLATFORM = 5,
  OSM_SURFACE_SEA_FLOOR = 6
};

/* API 1.3 ship metadata flags (OsmShipState.ship_flags). */
enum {
  OSM_SHIP_IS_STATION = 1,
  OSM_SHIP_IS_PRIVATE = 2,
  OSM_SHIP_IS_PIRATE = 4,
  OSM_SHIP_HAS_BAR = 8,
  OSM_SHIP_HAS_PANTRY = 16,
  OSM_SHIP_HAS_GRAV_LS = 32,
  OSM_SHIP_DOCKED_IN_BAY = 64,
  OSM_SHIP_DIRECTLY_ABOARD = 128
};

typedef struct OsmShipState {
  uint32_t size;   /* the header sets it */
  uint32_t has;    /* OSM_HAS_ bits. Where one is off, the ship has no such thing or it isn't known: show no number */
  uint32_t alert;  /* OSM_GREEN, OSM_YELLOW, OSM_RED */
  uint32_t on;     /* what works and is on now */
  uint32_t fitted; /* what the ship has at all: a thing that is fitted and not on is off or broken */
  float structure; /* what is left of the hull's own hit points */
  float worst_system; /* what is left of the system that is worst off */
  float fuel;
  float capacitor;
  float shields[6]; /* front, back, left, right, top, bottom: the charge */
  float sensor_range_ft;
  float speed_fps;  /* against what the ship flies in: the planet, the system */
  char name[64];
  char design[64];
  /* API 1.1 trailing fields (guarded by `size` and OSM_HAS_* bits) */
  float forward[3];
  float up[3];
  float velocity_fps[3];
  float altitude_ft;
  float gravity_fps2;
  uint32_t in_atmosphere;
  uint32_t ftl_state;
  float ftl_charge;
  float ftl_power_need;
  char ftl_dest[64];
  uint32_t target_id;
  float target_range_ft;
  float target_shield_avg; /* 0..1, or -1.0f when absent / !OSM_TARGET_HAS_SHIELD */
  uint32_t target_stance;
  uint32_t bays_total;
  uint32_t bays_ready;
  uint32_t turrets_total;
  uint32_t turrets_ready;
  uint32_t incoming_missiles;
  /* API 1.2 trailing fields (guarded by `size` and OSM_HAS_* bits) */
  int32_t throttle;             /* -10 to 10 */
  float capacitor_units;
  float capacitor_most;
  float shield_units;
  float shield_units_working;
  int32_t warp_setting;
  uint32_t burning;
  char place[64];               /* planet or system name */
  /* API 1.3 trailing fields (guarded by `size` and OSM_HAS_CREW_META) */
  uint32_t crew_capacity;
  uint32_t empire_id;
  char dominant_species[64];
  uint32_t ship_structure;      /* 0=Hull, 1=Starship, 2=Spaceship, 4=Station */
  uint32_t ship_flags;          /* OSM_SHIP_* bits */
  float trade_range_ft;
  uint32_t park_spacecraft;
  float repair_secs;
  float cargo_used;
  float cargo_cap;
  OsmShip parent_ship;
  float to_parent[12];
} OsmShipState;

/* OsmContact.kind */
enum {
  OSM_CONTACT_OTHER = 0,
  OSM_CONTACT_SHIP = 1,
  OSM_CONTACT_STATION = 2,
  OSM_CONTACT_MISSILE = 3,
  OSM_CONTACT_PERSON = 4,
  OSM_CONTACT_VEHICLE = 5,
  OSM_CONTACT_ANIMAL = 6,
  OSM_CONTACT_BUILDING = 7,
  OSM_CONTACT_PLANET = 8, /* or a moon */
  OSM_CONTACT_STAR = 9,
  OSM_CONTACT_ASTEROID = 10
};
/* OsmContact.stance */
enum { OSM_UNKNOWN = 0, OSM_OWN = 1, OSM_FRIEND = 2, OSM_NEUTRAL = 3, OSM_ENEMY = 4 };
/* OsmContact.flags. OSM_HIDES is what the game calls an "Unidentified Contact": a cloaked ship close by, or a ship with
 * everything off. The game doesn't say which. */
enum { OSM_HIDES = 1, OSM_SHIELDS_UP = 2, OSM_LOCKED_ON = 4, OSM_IS_OURS = 8, OSM_COMES_AT_US = 16 };

typedef struct OsmContact {
  uint32_t id; /* the same for as long as the contact is there */
  uint32_t kind;
  uint32_t stance;
  uint32_t flags;
  float at[3]; /* feet, in the ship's frame */
  char name[64];
  char line[64]; /* a second line, such as the design's name; often empty */
  /* API 1.2 trailing fields (guarded by `stride`) */
  float velocity_fps[3];
  float plane_ft; /* height over the system plane */
} OsmContact;

/* OsmSystem.kind, OsmEvent.system */
enum {
  OSM_SYSTEM_CONSOLE = 1,
  OSM_SYSTEM_FUEL = 2,
  OSM_SYSTEM_DRIVE = 3,
  OSM_SYSTEM_HOLD = 4,
  OSM_SYSTEM_HULL = 5,
  OSM_SYSTEM_VEHICLE_LAUNCH = 6,
  OSM_SYSTEM_LIFE_SUPPORT = 7,
  OSM_SYSTEM_POWER_PLANT = 8,
  OSM_SYSTEM_SENSORS = 9,
  OSM_SYSTEM_SHIELDS = 10,
  OSM_SYSTEM_SURGERY = 11,
  OSM_SYSTEM_TRANSPORTER = 12,
  OSM_SYSTEM_TURRET = 13,
  OSM_SYSTEM_WEAPON = 14,
  OSM_SYSTEM_FTL = 15,
  OSM_SYSTEM_CAPACITOR = 16,
  OSM_SYSTEM_VEHICLE_LANDING = 17
};

typedef struct OsmSystem {
  uint32_t kind;
  uint32_t part;   /* which one, where a ship can have several of the kind; else 0 */
  uint32_t placed; /* 1: `at` is known; 0: no part of the ship says where the system sits, as with its hull, its fuel and its hold */
  float left;      /* what is left of its hit points */
  float at[3];     /* feet, in the ship's frame: the middle of its station, turret, launcher or service panel */
  /* API 1.2 trailing fields (guarded by `stride`) */
  uint32_t on;     /* 1 when powered/enabled */
  char name[64];   /* game's own display name */
} OsmSystem;

/* OsmStation.kind */
enum {
  OSM_STATION_COMMAND = 1, /* the captain's chair */
  OSM_STATION_HELM = 2,
  OSM_STATION_NAVIGATION = 3,
  OSM_STATION_SENSORS = 4,
  OSM_STATION_SHIELDS = 5,
  OSM_STATION_FIRE_CONTROL = 6,
  OSM_STATION_ENGINEER = 7,
  OSM_STATION_POWER_RELAY = 8,
  OSM_STATION_TRANSPORTER = 9,
  OSM_STATION_SURGERY = 10,
  OSM_STATION_TURRET = 11
};
/* OsmStation.who */
enum { OSM_NOBODY = 0, OSM_CREW = 1, OSM_OTHER_PLAYER = 2, OSM_THIS_PLAYER = 3 };

typedef struct OsmStation {
  uint32_t part; /* its part in the ship, the same for as long as a display is open; as OsmSystem.part of a console or a turret */
  uint32_t kind;
  uint32_t who; /* who sits or stands at it now: OSM_OTHER_PLAYER and up is a player */
  float at[3];  /* feet, in the ship's frame: its middle */
} OsmStation;

/* OsmEvent.kind, and what `value` is then */
enum {
  OSM_EVENT_ALERT = 1,          /* the new alert, as in OsmShipState */
  OSM_EVENT_HIT = 2,            /* the share of the structure it took, 0 when only a shield or a system lost something */
  OSM_EVENT_SIDE_LOW = 3,       /* the side's charge now: it fell under 0.25 */
  OSM_EVENT_SIDE_DOWN = 4,      /* 0 */
  OSM_EVENT_SYSTEM_DAMAGED = 5, /* what is left of it */
  OSM_EVENT_SYSTEM_LOST = 6,    /* 0 */
  OSM_EVENT_CONTACT_NEW = 7,    /* its distance in feet */
  OSM_EVENT_CONTACT_GONE = 8,   /* its last distance in feet */
  OSM_EVENT_LANDED = 9,         /* 0, as for those that follow */
  OSM_EVENT_TOOK_OFF = 10,
  OSM_EVENT_FTL_ON = 11,
  OSM_EVENT_FTL_OFF = 12,
  /* API 1.1 */
  OSM_EVENT_MISSILE_INCOMING = 13, /* count of incoming missiles; `contact` is nearest missile id */
  OSM_EVENT_HULL_THRESHOLD = 14,   /* 75, 50, 25, or 10 percent crossed downward */
  OSM_EVENT_SYSTEM_THRESHOLD = 15, /* 50, 25, or 0 percent crossed downward */
  OSM_EVENT_POWER_LOW = 16,
  OSM_EVENT_FUEL_LOW = 17,
  OSM_EVENT_LIFE_SUPPORT_LOW = 18,
  /* API 1.2 */
  OSM_EVENT_WEAPONS_FIRED = 19,
  OSM_EVENT_TURRETS_FIRED = 20,
  OSM_EVENT_UNDER_FIRE = 21,
  OSM_EVENT_AIR_LOST = 22,
  OSM_EVENT_POWER_LOST = 23,
  OSM_EVENT_FIRE = 24,
  OSM_EVENT_SHIELDS_UP = 25,
  OSM_EVENT_SHIELDS_OFF = 26,
  /* API 1.3 (dispatched to mods holding UseUi even without UseEvents) */
  OSM_EVENT_INTERACT = 27,
  OSM_EVENT_UI_CHOICE = 28
};

/* OsmEvent.flags for OSM_EVENT_HIT */
enum {
  OSM_HIT_HAS_AT = 1,
  OSM_HIT_SHIELD = 2
};

typedef struct OsmEvent {
  uint32_t size;
  uint32_t kind;
  uint32_t side;    /* 0: not about a side, or it isn't known */
  uint32_t system;  /* OSM_SYSTEM_, 0: not about a system */
  uint32_t part;    /* as in OsmSystem */
  uint32_t contact; /* OsmContact.id, 0: not about a contact */
  float value;
  /* API 1.1 trailing fields (guarded by `size`) */
  float at[3];      /* ship-frame impact position when OSM_HIT_HAS_AT is set */
  uint32_t flags;   /* OSM_HIT_* bits */
  float severity;   /* 0..1 */
} OsmEvent;

/* Audio channels (osm_sound_load). */
enum {
  OSM_AUDIO_VOICE = 0,
  OSM_AUDIO_KLAXON = 1,
  OSM_AUDIO_SFX = 2,
  /* API 1.3 */
  OSM_AUDIO_AMBIENT = 3,
  OSM_AUDIO_CHATTER = 4
};

/* Particle billboard styles (OsmParticle.style). */
enum {
  OSM_PARTICLE_SPARK = 0,
  OSM_PARTICLE_SMOKE = 1,
  OSM_PARTICLE_FIRE = 2,
  OSM_PARTICLE_FLASH = 3
};

/* Dynamic light in ship frame (osm_light_set). */
typedef struct OsmLight {
  float at[3];          /* ship frame, feet */
  float dir[3];         /* normalized spot direction */
  float rgb[3];         /* clamped to [0, 4] */
  float range_ft;       /* kL = 2/max(r,1), kQ = 12/max(r^2,1) */
  float cos_inner;      /* spot inner cone cosine */
  float cos_outer;      /* <= -1 for omnidirectional point light */
  uint32_t aboard_only; /* 0 or 1 */
} OsmLight;

/* Camera-facing billboard particle emitted in ship frame (osm_particles_emit). */
typedef struct OsmParticle {
  float at[3];
  float vel[3];
  float size_start;
  float size_end;
  uint32_t rgba_start;
  uint32_t rgba_end;
  float lifetime;
  float drag;
  float gravity;
  uint32_t style; /* OSM_PARTICLE_* */
} OsmParticle;

/* Part entry returned by osm_parts_tagged. */
typedef struct OsmTaggedPart {
  uint32_t part;
  uint32_t part_type;
  uint32_t is_room;
  float min[3];
  float max[3];
  char group[128];
} OsmTaggedPart;

/* Custom indexed mesh description (osm_mesh_create). Not mirrored in cases/layout.json because it holds pointers. */
typedef struct OsmMeshDesc {
  const float* positions;      /* 3 floats per vertex */
  const float* normals;        /* 3 floats per vertex, or NULL */
  const float* uvs;            /* 2 floats per vertex, or NULL */
  uint32_t vertex_count;
  const uint32_t* indices;     /* 3 indices per triangle */
  uint32_t index_count;
  const uint8_t* texture_rgba; /* RGBA8 pixels, top row first (v = 0 is the bottom row), or NULL */
  uint32_t texture_w;
  uint32_t texture_h;
  float emissive;              /* 0..4 */
  uint32_t double_sided;       /* 0 or 1 */
  const char* pack_id;         /* owning pack id for budget accounting, or NULL */
} OsmMeshDesc;

/* A display's own frame, for osm_viewer and the osm_scene_ calls. Feet; the middle of its face is 0. A hologram, and a display that rises ("up" in
 * `options`), has a level face and the axes of the ship: x starboard, y the bow, z up. Any other has the axes of its face: x to the right for one
 * who looks at it, y up, z out of it. */
typedef struct OsmDisplayInfo {
  uint32_t size;
  OsmShip ship; /* the ship it is in */
  float at[3];  /* the middle of the face, in the ship's frame */
  float width_ft, height_ft; /* the sides of the face, along x and y of the display's frame, or as near to them as the face lies */
  uint32_t px_w, px_h;       /* the size of its panel picture: 1024 on the long side */
  uint32_t hologram;         /* 1: a kind that stands over its face; 0: a kind that lies on it. As mod.json says */
  uint32_t look;             /* the number behind the kind in the tag, 0 for none */
  uint32_t high;             /* 1 with an h behind that number */
  uint32_t scale_100;        /* the size asked for, in hundredths: 100 for none. The mod goes by it, the host doesn't */
  char kind[32];             /* which of the mod's displays */
  char options[64];          /* what else the tag says, words with a space between two. In version 1.0 one word: "up" */
  /* API 1.2 trailing fields (guarded by `size`) */
  float raise_ft;            /* from -f<n> of #osd2- / #osm1-; 0 if omitted */
  OsmBuilding building;      /* owning building handle (then ship == 0) */
  float place[3];            /* display face center in planet-local feet (or system-local in space) */
  uint32_t holo;             /* 1 when tag carries -holo */
} OsmDisplayInfo;

/* ---- API 1.2 structs ---- */

typedef struct OsmRoom { char name[64]; float air; } OsmRoom;
typedef struct OsmNeed { char name[64]; uint32_t count; } OsmNeed;

enum { OSM_SHOT_BAY = 1, OSM_SHOT_TURRET = 2, OSM_SHOT_AT_SHIP = 3, OSM_SHOT_OTHER = 4 };
typedef struct OsmShot { uint32_t id; uint32_t by; float from[3], to[3]; float age; } OsmShot;

enum { OSM_WEAPON_BAY = 1, OSM_WEAPON_TURRET = 2 };
enum { OSM_WEAPON_OFF = 0, OSM_WEAPON_READY = 1, OSM_WEAPON_FIRING = 2, OSM_WEAPON_BROKEN = 3 };
typedef struct OsmWeapon { uint32_t part, kind, number, state; float at[3]; } OsmWeapon;

enum { OSM_AT_NOWHERE = 0, OSM_AT_SPACE = 1, OSM_AT_PLANET = 2, OSM_AT_CITY = 3 };
typedef struct OsmWhere { uint32_t size; uint32_t at; OsmShip aboard; uint32_t breathable; uint32_t night; } OsmWhere;

enum { OSM_STAR_EXPLORED = 1, OSM_STAR_EMPTY = 2, OSM_STAR_BLACK_HOLE = 4, OSM_STAR_CITY = 8 };
typedef struct OsmMapStar { uint32_t id; uint32_t flags; float at[3]; char name[64]; } OsmMapStar;
typedef struct OsmMapLane { uint32_t from, to; uint32_t explored; } OsmMapLane;

/* ---- API 1.3 structs (strictly 4-byte aligned uint32_t / float + fixed char[N] only) ---- */

typedef struct OsmArchetypeDesc {
  char species_key[64];
  uint32_t dna_hash;
  uint32_t chroma;
  uint32_t outfit_kind;            /* OSM_OUTFIT_* */
  uint32_t accent_rgba_primary;
  uint32_t accent_rgba_secondary;
  float body_scale_hint;
  char custom_pack_id[64];
  char custom_rig_file[64];
  char outfit_pack_id[64];
  char outfit_tex_file[64];
} OsmArchetypeDesc;

typedef struct OsmActorInstance {
  uint32_t actor_id;
  OsmArchetype archetype;
  float xform[12];
  uint32_t clip_a;
  uint32_t clip_b;
  float phase_a;
  float phase_b;
  float blend;
  float head_yaw;
  float head_pitch;
  uint32_t tint_rgba;
  float light[4];                  /* [r, g, b, sun_share]; sun_share < 0 auto-samples */
  OsmMesh prop_mesh;
  uint32_t flags;                  /* OSM_ACTOR_* */
} OsmActorInstance;

typedef struct OsmFloorSample {
  uint32_t size;
  float floor_z;
  float normal[3];
  float ceiling_z;
  uint32_t room_id;
  char room_name[64];
  uint32_t in_gravity_well;
  uint32_t has_floor;
} OsmFloorSample;

typedef struct OsmWalkRoom {
  uint32_t room_id;
  char name[64];
  uint32_t room_type;
  uint32_t access;
  uint32_t gravity_type;
  float gravity_up[3];
  float air;
  uint32_t light_state;
  uint32_t sunlit;
  float bbox_min[3];
  float bbox_max[3];
} OsmWalkRoom;

enum {
  OSM_EDGE_WALK = 0,
  OSM_EDGE_DOOR = 1,
  OSM_EDGE_LADDER = 2,
  OSM_EDGE_LIFT = 3,
  OSM_EDGE_AIRLOCK = 4,
  OSM_EDGE_STAIR = 5
};

typedef struct OsmWalkEdge {
  uint32_t edge_id;
  uint32_t edge_kind;
  uint32_t from_room;
  uint32_t to_room;
  uint32_t part_id;
  float p0[3];
  float p1[3];
  uint32_t access;
  uint32_t open;
  uint32_t locked;
  uint32_t lift_id;
  uint32_t stop_index;
  char stop_name[32];
  float gravity_up[3];
} OsmWalkEdge;

enum {
  OSM_SPOT_GENERIC = 0,
  OSM_SPOT_BERTH = 1,
  OSM_SPOT_STATION = 2,
  OSM_SPOT_SEAT = 3,
  OSM_SPOT_WORK = 4,
  OSM_SPOT_WAYPOINT = 5,
  OSM_SPOT_ITEM = 6,
  OSM_SPOT_GAME_TABLE = 7,
  OSM_SPOT_CITIZEN_POST = 8,
  OSM_SPOT_TROOP_POST = 9,
  OSM_SPOT_LIVESTOCK_POST = 10,
  OSM_SPOT_STATION_DESIGNER = 11,
  OSM_SPOT_PARKING_SPOT = 12,
  OSM_SPOT_VEHICLE_BAY = 13
};

typedef struct OsmWalkSpot {
  uint32_t spot_id;
  uint32_t spot_kind;
  uint32_t room_id;
  uint32_t part_id;
  float pos[3];
  float facing[3];
  uint32_t posture;
  uint32_t occupied;
  float gravity_up[3];
  uint32_t berth_type;
  uint32_t flags;
} OsmWalkSpot;

typedef struct OsmRosterEntry {
  uint32_t berth_id;
  uint32_t occ_id;
  char occ_name[64];
  uint32_t berth_type;
  uint32_t role;
  char species_key[64];
  uint32_t flags;
} OsmRosterEntry;

typedef struct OsmCityInfo {
  uint32_t size;
  uint32_t settlement_kind;        /* OSM_SETTLEMENT_* */
  uint32_t capitol_id;
  uint32_t empire_id;
  char name[64];
  char resident_species[64];
  uint32_t residents;
  uint32_t employed;
  uint32_t has_morale;
  float morale_x100;
  uint32_t has_air;
  uint32_t power_short;
  float sun_elev_rad;
  float sun_level;
  uint32_t wx_condition;
  uint32_t hazard_kind;
  float wind_fps[3];
  uint32_t flags;
} OsmCityInfo;

enum { OSM_BUILDING_MAX_ENTRANCES = 16 };

typedef struct OsmBuildingInfo {
  OsmBuilding handle;
  uint32_t industry_type;
  uint32_t capitol_id;
  uint32_t empire_id;
  uint32_t platform_id;
  uint32_t enclosure_id;
  uint32_t is_military;
  uint32_t is_undersea;
  uint32_t design_loaded;
  uint32_t under_construction;
  uint32_t residents;
  uint32_t workers;
  float transform[12];             /* planet-local feet */
  float site_min[3];               /* building-local feet */
  float site_max[3];               /* building-local feet */
  float hull_min[3];               /* building-local feet */
  float hull_max[3];               /* building-local feet */
  uint32_t entrance_count;
  float entrances[OSM_BUILDING_MAX_ENTRANCES][3]; /* planet-local feet */
} OsmBuildingInfo;

typedef struct OsmRoadSegment {
  uint32_t road_type;              /* 11-13 legacy geo-roads, 20-25 road net */
  uint32_t flags;                  /* bridge/tunnel flags */
  float width_ft;
  float start_alt_msl;
  float end_alt_msl;
  float start_xyz[3];              /* planet-local feet */
  float end_xyz[3];                /* planet-local feet */
} OsmRoadSegment;

typedef struct OsmFenceSegment {
  uint32_t platform_id;
  uint32_t enclosure_id;
  float height_ft;
  float start_xyz[3];              /* planet-local feet */
  float end_xyz[3];                /* planet-local feet */
} OsmFenceSegment;

typedef struct OsmSurfaceSample {
  uint32_t size;
  uint32_t has_surface;
  uint32_t surface_kind;           /* OSM_SURFACE_* */
  uint32_t pavement_type;
  uint32_t platform_id;
  float alt_msl;
  float sea_depth_ft;
  float surface_xyz[3];            /* planet-local feet */
  float normal[3];
  float north[3];
  float east[3];
  float up[3];
} OsmSurfaceSample;

typedef struct OsmWorldFrame {
  uint32_t size;
  uint32_t world_id;
  uint32_t world_kind;
  float radius_ft;
  float utc_s;
  float sun_phase;
  uint32_t in_enclosure;
  float ambient_rgb[3];
  float fog_density;
  float fog_rgb[3];
} OsmWorldFrame;

typedef struct OsmServerActor {
  uint32_t atom_id;
  uint32_t parent_kind;            /* OSM_FRAME_* */
  uint32_t parent_handle;
  float pos[3];
  float yaw;
  float speed;
  uint32_t npc_role;
  uint32_t station_id;
  uint32_t posture;
  char species_key[64];
  uint32_t chroma;
  uint32_t flags;                  /* OSM_SA_* */
} OsmServerActor;

typedef struct OsmActorCue {
  uint32_t flags;
  char bubble_text[128];
  float bubble_duration_s;
  float glance_dir[3];
  uint32_t has_glance;
  uint32_t idle_hint;
} OsmActorCue;

typedef struct OsmPlayerView {
  uint32_t size;
  uint32_t parent_kind;            /* OSM_FRAME_* */
  uint32_t parent_handle;
  float pos[3];
  float eye[3];
  float look[3];
  char room_name[64];
  uint32_t flags;
} OsmPlayerView;

typedef struct OsmDialogueCard {
  uint32_t size;
  uint32_t actor_id;
  char speaker[64];
  char subtitle[64];
  char body[256];
  uint32_t choice_count;
  char choices[4][64];
  uint32_t flags;
} OsmDialogueCard;

/* "up": the face is a plate in the floor or on a table. The display rests in it, and rises out of it while a player sits at the command station that is nearest to
 * the face. The mod does that, with osm_stations, osm_pace and, for a panel, osm_scene_panel. */

/* A color: 0xRRGGBBAA, not multiplied by its alpha. */
#define OSM_RGBA(r, g, b, a) ((uint32_t)(r) << 24 | (uint32_t)(g) << 16 | (uint32_t)(b) << 8 | (uint32_t)(a))

/* `align` of the text calls: where x lies in the line of text, and OSM_BOLD added for bold letters. */
enum { OSM_AT_LEFT = 0, OSM_AT_MIDDLE = 1, OSM_AT_RIGHT = 2, OSM_BOLD = 4 };

/* ---------------------------------------------------------------- The host gives */

/* A call that isn't on the mod's list (`uses` in mod.json) does nothing and answers 0; the log says so once.
 * osm_log, osm_aboard, osm_viewer, osm_option, osm_pace, osm_ship_pace and the data calls may come from any thread and at any time between osm_mod_start and
 * osm_mod_stop. The drawing calls count only inside a call that the mod got from the host. */

#if defined(__wasm__)
#define OSM_CALL(name) __attribute__((import_module("osm"), import_name(#name))) extern
#else
#define OSM_CALL(name) static inline
#endif

/* One line in the log, with the mod's id before it. */
OSM_CALL(osm_log) void osm_log(const char* text);

/* 1: the player is aboard the ship this display is in. From outside a display should show nothing that the crew alone
 * may know. */
OSM_CALL(osm_aboard) int osm_aboard(OsmDisplay display);

/* Where the viewer's eye was in the last picture, in feet, in the display's own frame (OsmDisplayInfo). 0: it isn't known, and `eye` is 0, 0, 0. */
OSM_CALL(osm_viewer) int osm_viewer(OsmDisplay display, float eye[3]);

/* The ship as it was at the last copy, at most a tenth of a second ago. 0: nothing is known of it, and the struct is empty. */
static inline int osm_ship_state(OsmShip ship, OsmShipState* out);

/* These write up to `most` entries, `stride` bytes apart (sizeof of the struct), and answer how many there are, which can be more.
 * Systems: all that the ship has, damaged or not, always in one order. */
OSM_CALL(osm_systems) uint32_t osm_systems(OsmShip ship, OsmSystem* out, uint32_t stride, uint32_t most);
/* Stations: all that the ship has, always in one order. */
OSM_CALL(osm_stations) uint32_t osm_stations(OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most);
/* Contacts: the nearest first. The ship itself isn't among them. */
OSM_CALL(osm_contacts) uint32_t osm_contacts(OsmShip ship, OsmContact* out, uint32_t stride, uint32_t most);
/* Where they come from. 0: there are none to be had, as without working sensors; 1: the sensor station's own list; 2: what is around
 * the ship, as far as its sensors reach. */
OSM_CALL(osm_contacts_source) uint32_t osm_contacts_source(OsmShip ship);

/* The shape of the ship: the triangles of its hull parts as they are built, in the ship's frame, nine floats each (three corners of x, y, z), seen from outside where they run
 * counterclockwise. Writes up to `most` of them, from the one with the number `first` on, and answers how many there are. 0: they aren't ready, or the ship has no hull. The first
 * call has them made ready, which takes a while, so ask again at the next draw. They stay the same, in one order, for as long as a display is open. A large ship has several
 * hundred thousand: take a piece at each draw, and keep what you make of them. */
OSM_CALL(osm_ship_triangles) uint32_t osm_ship_triangles(OsmShip ship, uint32_t first, float* xyz, uint32_t most);

/* The choice the player made for an option of mod.json, or its default. 0: there is no such option, and the text is empty. */
OSM_CALL(osm_option) int osm_option(const char* id, char* out, uint32_t most);

/* How often osm_display_draw is called for this display: 1 to 60 times a second, 10 from the start; other numbers count as the nearest of these. Ask for more while
 * something moves, and for 10 again when it rests. Ship data stays at 10 a second. */
OSM_CALL(osm_pace) void osm_pace(OsmDisplay display, uint32_t times_a_second);

/* Every display can have a panel picture and a scene, whatever its kind. Both are drawn as they were given last. */
OSM_CALL(osm_panel_begin) void osm_panel_begin(OsmDisplay display, uint32_t rgba); /* the ground */
OSM_CALL(osm_panel_rect) void osm_panel_rect(float x, float y, float w, float h, float radius, uint32_t rgba); /* filled */
OSM_CALL(osm_panel_line) void osm_panel_line(float x1, float y1, float x2, float y2, float width, uint32_t rgba); /* round ends */
OSM_CALL(osm_panel_shape) void osm_panel_shape(const float* xy, uint32_t points, uint32_t rgba);
OSM_CALL(osm_panel_text) void osm_panel_text(float x, float y, float size, uint32_t align, uint32_t rgba, const char* text);
OSM_CALL(osm_panel_pixels) void osm_panel_pixels(uint32_t w, uint32_t h, const uint8_t* rgba);
OSM_CALL(osm_panel_end) void osm_panel_end(void);

OSM_CALL(osm_scene_begin) void osm_scene_begin(OsmDisplay display);
OSM_CALL(osm_scene_lines) void osm_scene_lines(const float* xyz, uint32_t points, float width_px, uint32_t rgba);
OSM_CALL(osm_scene_points) void osm_scene_points(const float* xyz, uint32_t points, float size_px, uint32_t rgba);
OSM_CALL(osm_scene_mesh) void osm_scene_mesh(const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba);
OSM_CALL(osm_scene_text) void osm_scene_text(float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text);
OSM_CALL(osm_scene_panel) void osm_scene_panel(const float corner[3], const float right[3], const float up[3]);
OSM_CALL(osm_scene_end) void osm_scene_end(void);

/* ---- API 1.1 host calls ---- */

/* How often osm_ship_draw is called for this ship: 1 to 60 Hz, default 10. */
OSM_CALL(osm_ship_pace) void osm_ship_pace(OsmShip ship, uint32_t times_a_second);

/* Audio (uses: "audio"). */
OSM_CALL(osm_sound_load) OsmSound osm_sound_load(const char* pack_id, const char* file, uint32_t channel);
OSM_CALL(osm_sound_play) uint32_t osm_sound_play(OsmSound sound, OsmShip ship, const float at[3], float gain, float pitch, uint32_t loop);
OSM_CALL(osm_sound_stop) void osm_sound_stop(uint32_t voice);
OSM_CALL(osm_sound_set) void osm_sound_set(uint32_t voice, float gain, float pitch);
OSM_CALL(osm_sound_free) void osm_sound_free(OsmSound sound);
OSM_CALL(osm_audio_mute_stock_alert) void osm_audio_mute_stock_alert(OsmShip ship, uint32_t mask);

/* Ship-level effects & particles (uses: "effects"). */
OSM_CALL(osm_particles_emit) void osm_particles_emit(OsmShip ship, const OsmParticle* list, uint32_t count);
OSM_CALL(osm_ship_scene_begin) void osm_ship_scene_begin(OsmShip ship);
OSM_CALL(osm_ship_scene_lines) void osm_ship_scene_lines(const float* xyz, uint32_t points, float width_px, uint32_t rgba);
OSM_CALL(osm_ship_scene_points) void osm_ship_scene_points(const float* xyz, uint32_t points, float size_px, uint32_t rgba);
OSM_CALL(osm_ship_scene_mesh) void osm_ship_scene_mesh(const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba);
OSM_CALL(osm_ship_scene_text) void osm_ship_scene_text(float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text);
OSM_CALL(osm_ship_scene_end) void osm_ship_scene_end(void);

/* Dynamic lights & interior ambient scaling (uses: "lights"). */
OSM_CALL(osm_light_set) void osm_light_set(OsmShip ship, uint32_t slot, const OsmLight* light);
OSM_CALL(osm_light_clear) void osm_light_clear(OsmShip ship, uint32_t slot);
OSM_CALL(osm_room_light_scale) void osm_room_light_scale(OsmShip ship, const char* room_name, float r, float g, float b);

/* Animated / custom 3D parts (uses: "parts"). */
OSM_CALL(osm_parts_tagged) uint32_t osm_parts_tagged(OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_part_hide) void osm_part_hide(OsmShip ship, uint16_t part_id, uint32_t hidden);
OSM_CALL(osm_part_mesh_of) OsmMesh osm_part_mesh_of(OsmShip ship, uint16_t part_id);
OSM_CALL(osm_mesh_create) OsmMesh osm_mesh_create(const OsmMeshDesc* desc);
OSM_CALL(osm_mesh_free) void osm_mesh_free(OsmMesh mesh);
OSM_CALL(osm_draw_mesh) void osm_draw_mesh(OsmShip ship, OsmMesh mesh, const float mat4[16], uint32_t tint_rgba, float emissive);

/* Read-only access to signed asset packs (uses: "packs"). */
OSM_CALL(osm_pack_list) uint32_t osm_pack_list(const char* pack_type, char* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_pack_file) uint32_t osm_pack_file(const char* pack_id, const char* file, uint8_t* out, uint32_t most);

/* Decode a PNG image into RGBA8 pixels (available to every mod; hard cap: 2048x2048 / 16777216 bytes).
 * Returns 1 on success, 0 on invalid/corrupt/oversized PNG or w*h*4 > max_bytes.
 * Passing out_rgba == NULL queries dimensions only (still validates PNG and caps). */
OSM_CALL(osm_image_decode) uint32_t osm_image_decode(const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h, uint8_t* out_rgba, uint32_t max_bytes);

/* ---- API 1.2 host calls ---- */

OSM_CALL(osm_rooms) uint32_t osm_rooms(OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_repair_needs) uint32_t osm_repair_needs(OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_shots) uint32_t osm_shots(OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_weapons) uint32_t osm_weapons(OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most);
#if !defined(__wasm__)
OSM_CALL(osm_where) int osm_where(OsmWhere* out);
#else
static inline int osm_where(OsmWhere* out);
#endif
OSM_CALL(osm_map_version) uint32_t osm_map_version(void);
OSM_CALL(osm_map_stars) uint32_t osm_map_stars(OsmMapStar* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_map_lanes) uint32_t osm_map_lanes(OsmMapLane* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_map_route) uint32_t osm_map_route(OsmShip ship, uint32_t* star_ids, uint32_t most);
OSM_CALL(osm_map_here) int osm_map_here(OsmShip ship, float at[3], uint32_t* selected_star);
OSM_CALL(osm_map_galaxy) int osm_map_galaxy(uint32_t* w, uint32_t* h, float* radius_pc, float* core_pc, uint8_t* rgba, uint32_t max_bytes);
OSM_CALL(osm_files) uint32_t osm_files(const char* option, char* names, uint32_t stride, uint32_t most);
OSM_CALL(osm_file_read) uint32_t osm_file_read(const char* option, const char* name, uint32_t offset, uint8_t* out, uint32_t most);
OSM_CALL(osm_music_play) int osm_music_play(const char* option, const char* name, float gain, float fade_s, uint32_t loop);
OSM_CALL(osm_music_stop) void osm_music_stop(float fade_s);
OSM_CALL(osm_panel_view) int osm_panel_view(OsmDisplay display, uint32_t px);
OSM_CALL(osm_ship_aboard) int osm_ship_aboard(OsmShip ship);
OSM_CALL(osm_sound_playing) int osm_sound_playing(uint32_t voice);

/* ---- API 1.3 host calls ---- */

/* GPU-instanced actors, rigs, and clips (uses: "actors"). */
OSM_CALL(osm_archetype_from_species) OsmArchetype osm_archetype_from_species(const OsmArchetypeDesc* desc);
OSM_CALL(osm_archetype_ready) uint32_t osm_archetype_ready(OsmArchetype arch);
OSM_CALL(osm_archetype_free) void osm_archetype_free(OsmArchetype arch);
OSM_CALL(osm_clip_load) OsmClip osm_clip_load(const char* pack_id, const char* file);
OSM_CALL(osm_actors_submit) uint32_t osm_actors_submit(uint32_t frame_kind, uint32_t frame_handle, const OsmActorInstance* list, uint32_t stride, uint32_t count);

/* Ship, building, and world navigation queries (uses: "world"). */
OSM_CALL(osm_ship_walk_rooms) uint32_t osm_ship_walk_rooms(OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_ship_walk_edges) uint32_t osm_ship_walk_edges(OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_ship_walk_spots) uint32_t osm_ship_walk_spots(OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most);
static inline uint32_t osm_ship_floor_sample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out);
OSM_CALL(osm_ship_roster) uint32_t osm_ship_roster(OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_empire_person_name) uint32_t osm_empire_person_name(uint32_t empire_id, uint32_t seed, uint32_t sex, char* out, uint32_t most);
static inline uint32_t osm_city_info(OsmCityInfo* out);
OSM_CALL(osm_city_buildings) uint32_t osm_city_buildings(OsmBuildingInfo* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_world_roads) uint32_t osm_world_roads(OsmRoadSegment* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_city_fences) uint32_t osm_city_fences(OsmFenceSegment* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_building_walk_rooms) uint32_t osm_building_walk_rooms(OsmBuilding building, OsmWalkRoom* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_building_walk_edges) uint32_t osm_building_walk_edges(OsmBuilding building, OsmWalkEdge* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_building_walk_spots) uint32_t osm_building_walk_spots(OsmBuilding building, OsmWalkSpot* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_building_parts_tagged) uint32_t osm_building_parts_tagged(OsmBuilding building, const char* tag, OsmTaggedPart* out, uint32_t stride, uint32_t most);
static inline uint32_t osm_world_surface_sample(const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out);
static inline uint32_t osm_world_frame(OsmWorldFrame* out);

/* Server actor observation, cosmetic cues, and ambient walker mode (uses: "actors"). */
OSM_CALL(osm_server_actors) uint32_t osm_server_actors(OsmServerActor* out, uint32_t stride, uint32_t most);
OSM_CALL(osm_server_actor_cue) uint32_t osm_server_actor_cue(uint32_t atom_id, const OsmActorCue* cue);
OSM_CALL(osm_server_walker_mode) uint32_t osm_server_walker_mode(uint32_t mode);

/* Player gaze, speech bubbles, interact prompt, and non-pausing HUD card (uses: "ui"). */
static inline uint32_t osm_player_view(OsmPlayerView* out);
OSM_CALL(osm_speech_bubble) uint32_t osm_speech_bubble(uint32_t actor_id, const char* text, float duration_s, uint32_t style);
OSM_CALL(osm_ui_prompt) void osm_ui_prompt(uint32_t actor_id, const char* key_label, const char* text);
static inline uint32_t osm_ui_card_open(const OsmDialogueCard* card);
OSM_CALL(osm_ui_card_close) void osm_ui_card_close(void);

/* Sandboxed persistent per-mod storage (uses: "storage"). */
OSM_CALL(osm_store_get) uint32_t osm_store_get(const char* key, uint8_t* out, uint32_t most);
OSM_CALL(osm_store_set) uint32_t osm_store_set(const char* key, const uint8_t* data, uint32_t len);
OSM_CALL(osm_store_del) uint32_t osm_store_del(const char* key);
OSM_CALL(osm_store_list) uint32_t osm_store_list(const char* prefix, char* out, uint32_t stride, uint32_t most);

/* Frame-unambiguous spatial audio playback (uses: "audio"). */
OSM_CALL(osm_sound_play_in) uint32_t osm_sound_play_in(OsmSound sound, uint32_t frame_kind, uint32_t frame_handle, const float at[3], float gain, float pitch, uint32_t flags);

/* ---------------------------------------------------------------- The mod gives */

/* All of these are called on one thread, one at a time. */

#if defined(__wasm__)
#define OSM_GIVES(name) __attribute__((export_name(#name)))
#else
#define OSM_GIVES(name)
#endif

/* First. 0: it can't run, and nothing else is called. */
OSM_GIVES(osm_mod_start) int osm_mod_start(void);
/* Last. The host closes the displays before it. It isn't called when the game or Preview ends all at once. */
OSM_GIVES(osm_mod_stop) void osm_mod_stop(void);
/* A face with one of the mod's displays has come into view, and the same face later on again under another handle. `info` is the
 * host's: copy what is to stay. */
OSM_GIVES(osm_display_open) void osm_display_open(OsmDisplay display, const OsmDisplayInfo* info);
/* The display is gone: the ship left, or has another design; the display opens again under another handle where that has the face too. */
OSM_GIVES(osm_display_close) void osm_display_close(OsmDisplay display);
/* As often as osm_pace has it, never more than once a picture, while the display is seen. `seconds` run evenly from the mod's start. */
OSM_GIVES(osm_display_draw) void osm_display_draw(OsmDisplay display, double seconds);
/* Something happened to a ship that has one of the mod's displays open, or, for a mod without displays, to any ship in view. */
OSM_GIVES(osm_event) void osm_event(OsmShip ship, const OsmEvent* event);
#if defined(OSM_HAS_SHIP_DRAW)
/* API 1.1: called for every visible/aboard non-cloaked ship (even with zero #osd1- tags) at osm_ship_pace rate. */
OSM_GIVES(osm_ship_draw) void osm_ship_draw(OsmShip ship, double seconds);
#endif
#if defined(OSM_HAS_WORLD_TICK)
/* API 1.3: called once per world render frame even when no ship is in view. */
OSM_GIVES(osm_world_tick) void osm_world_tick(double seconds);
#endif
#if defined(OSM_HAS_BUILDING_DRAW)
/* API 1.3: called for visible buildings during world/building rendering. */
OSM_GIVES(osm_building_draw) void osm_building_draw(OsmBuilding building, double seconds);
#endif

#define OSM_NO_DISPLAYS \
  void osm_display_open(OsmDisplay display, const OsmDisplayInfo* info) { (void)display; (void)info; } \
  void osm_display_close(OsmDisplay display) { (void)display; } \
  void osm_display_draw(OsmDisplay display, double seconds) { (void)display; (void)seconds; }
#define OSM_NO_EVENTS \
  void osm_event(OsmShip ship, const OsmEvent* event) { (void)ship; (void)event; }
#define OSM_NO_SHIP_DRAW \
  void osm_ship_draw(OsmShip ship, double seconds) { (void)ship; (void)seconds; }
#define OSM_NO_WORLD_TICK \
  void osm_world_tick(double seconds) { (void)seconds; }
#define OSM_NO_BUILDING_DRAW \
  void osm_building_draw(OsmBuilding building, double seconds) { (void)building; (void)seconds; }

/* ---------------------------------------------------------------- How the two find each other */

#if defined(__wasm__)

__attribute__((import_module("osm"), import_name("osm_ship_state"))) extern int osm_host_ship_state(OsmShip ship, OsmShipState* out);
static inline int osm_ship_state(OsmShip ship, OsmShipState* out) {
  out->size = (uint32_t)sizeof *out;
  return osm_host_ship_state(ship, out);
}

__attribute__((import_module("osm"), import_name("osm_where"))) extern int osm_host_where(OsmWhere* out);
static inline int osm_where(OsmWhere* out) {
  if (!out) return 0;
  out->size = (uint32_t)sizeof *out;
  return osm_host_where(out);
}

__attribute__((import_module("osm"), import_name("osm_ship_floor_sample"))) extern uint32_t osm_host_ship_floor_sample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out);
static inline uint32_t osm_ship_floor_sample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host_ship_floor_sample(ship, at, up, out);
}

__attribute__((import_module("osm"), import_name("osm_city_info"))) extern uint32_t osm_host_city_info(OsmCityInfo* out);
static inline uint32_t osm_city_info(OsmCityInfo* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host_city_info(out);
}

__attribute__((import_module("osm"), import_name("osm_world_surface_sample"))) extern uint32_t osm_host_world_surface_sample(const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out);
static inline uint32_t osm_world_surface_sample(const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host_world_surface_sample(at, ref_alt_msl, platform_hint, out);
}

__attribute__((import_module("osm"), import_name("osm_world_frame"))) extern uint32_t osm_host_world_frame(OsmWorldFrame* out);
static inline uint32_t osm_world_frame(OsmWorldFrame* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host_world_frame(out);
}

__attribute__((import_module("osm"), import_name("osm_player_view"))) extern uint32_t osm_host_player_view(OsmPlayerView* out);
static inline uint32_t osm_player_view(OsmPlayerView* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host_player_view(out);
}

__attribute__((import_module("osm"), import_name("osm_ui_card_open"))) extern uint32_t osm_host_ui_card_open(const OsmDialogueCard* card);
static inline uint32_t osm_ui_card_open(const OsmDialogueCard* card) {
  if (!card) return 0;
  OsmDialogueCard copy = *card;
  if (copy.size == 0) copy.size = (uint32_t)sizeof copy;
  return osm_host_ui_card_open(&copy);
}

#else

typedef struct OsmHost {
  uint32_t size;    /* of this table, as the host has it */
  uint32_t version; /* OSM_API_VERSION of the host */
  void* self;       /* which mod this table is for; goes back with every call */
  void (*log)(void* self, const char* text);
  int (*aboard)(void* self, OsmDisplay display);
  int (*viewer)(void* self, OsmDisplay display, float* eye);
  int (*ship_state)(void* self, OsmShip ship, OsmShipState* out);
  uint32_t (*systems)(void* self, OsmShip ship, OsmSystem* out, uint32_t stride, uint32_t most);
  uint32_t (*stations)(void* self, OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most);
  uint32_t (*contacts)(void* self, OsmShip ship, OsmContact* out, uint32_t stride, uint32_t most);
  uint32_t (*contacts_source)(void* self, OsmShip ship);
  uint32_t (*ship_triangles)(void* self, OsmShip ship, uint32_t first, float* xyz, uint32_t most);
  int (*option)(void* self, const char* id, char* out, uint32_t most);
  void (*pace)(void* self, OsmDisplay display, uint32_t times_a_second);
  void (*panel_begin)(void* self, OsmDisplay display, uint32_t rgba);
  void (*panel_rect)(void* self, float x, float y, float w, float h, float radius, uint32_t rgba);
  void (*panel_line)(void* self, float x1, float y1, float x2, float y2, float width, uint32_t rgba);
  void (*panel_shape)(void* self, const float* xy, uint32_t points, uint32_t rgba);
  void (*panel_text)(void* self, float x, float y, float size, uint32_t align, uint32_t rgba, const char* text);
  void (*panel_pixels)(void* self, uint32_t w, uint32_t h, const uint8_t* rgba);
  void (*panel_end)(void* self);
  void (*scene_begin)(void* self, OsmDisplay display);
  void (*scene_lines)(void* self, const float* xyz, uint32_t points, float width_px, uint32_t rgba);
  void (*scene_points)(void* self, const float* xyz, uint32_t points, float size_px, uint32_t rgba);
  void (*scene_mesh)(void* self, const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba);
  void (*scene_text)(void* self, float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text);
  void (*scene_panel)(void* self, const float* corner, const float* right, const float* up);
  void (*scene_end)(void* self);
  /* API 1.1 trailing calls */
  void (*ship_pace)(void* self, OsmShip ship, uint32_t times_a_second);
  OsmSound (*sound_load)(void* self, const char* pack_id, const char* file, uint32_t channel);
  uint32_t (*sound_play)(void* self, OsmSound sound, OsmShip ship, const float* at, float gain, float pitch, uint32_t loop);
  void (*sound_stop)(void* self, uint32_t voice);
  void (*sound_set)(void* self, uint32_t voice, float gain, float pitch);
  void (*sound_free)(void* self, OsmSound sound);
  void (*audio_mute_stock_alert)(void* self, OsmShip ship, uint32_t mask);
  void (*particles_emit)(void* self, OsmShip ship, const OsmParticle* list, uint32_t count);
  void (*ship_scene_begin)(void* self, OsmShip ship);
  void (*ship_scene_lines)(void* self, const float* xyz, uint32_t points, float width_px, uint32_t rgba);
  void (*ship_scene_points)(void* self, const float* xyz, uint32_t points, float size_px, uint32_t rgba);
  void (*ship_scene_mesh)(void* self, const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba);
  void (*ship_scene_text)(void* self, float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text);
  void (*ship_scene_end)(void* self);
  void (*light_set)(void* self, OsmShip ship, uint32_t slot, const OsmLight* light);
  void (*light_clear)(void* self, OsmShip ship, uint32_t slot);
  void (*room_light_scale)(void* self, OsmShip ship, const char* room_name, float r, float g, float b);
  uint32_t (*parts_tagged)(void* self, OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most);
  void (*part_hide)(void* self, OsmShip ship, uint16_t part_id, uint32_t hidden);
  OsmMesh (*part_mesh_of)(void* self, OsmShip ship, uint16_t part_id);
  OsmMesh (*mesh_create)(void* self, const OsmMeshDesc* desc);
  void (*mesh_free)(void* self, OsmMesh mesh);
  void (*draw_mesh)(void* self, OsmShip ship, OsmMesh mesh, const float* mat4, uint32_t tint_rgba, float emissive);
  uint32_t (*pack_list)(void* self, const char* pack_type, char* out, uint32_t stride, uint32_t most);
  uint32_t (*pack_file)(void* self, const char* pack_id, const char* file, uint8_t* out, uint32_t most);
  uint32_t (*image_decode)(void* self, const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h, uint8_t* out_rgba, uint32_t max_bytes);
  /* API 1.2 trailing calls */
  uint32_t (*rooms)(void* self, OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most);
  uint32_t (*repair_needs)(void* self, OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most);
  uint32_t (*shots)(void* self, OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most);
  uint32_t (*weapons)(void* self, OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most);
  int (*where)(void* self, OsmWhere* out);
  uint32_t (*map_version)(void* self);
  uint32_t (*map_stars)(void* self, OsmMapStar* out, uint32_t stride, uint32_t most);
  uint32_t (*map_lanes)(void* self, OsmMapLane* out, uint32_t stride, uint32_t most);
  uint32_t (*map_route)(void* self, OsmShip ship, uint32_t* star_ids, uint32_t most);
  int (*map_here)(void* self, OsmShip ship, float at[3], uint32_t* selected_star);
  int (*map_galaxy)(void* self, uint32_t* w, uint32_t* h, float* radius_pc, float* core_pc, uint8_t* rgba, uint32_t max_bytes);
  uint32_t (*files)(void* self, const char* option, char* names, uint32_t stride, uint32_t most);
  uint32_t (*file_read)(void* self, const char* option, const char* name, uint32_t offset, uint8_t* out, uint32_t most);
  int (*music_play)(void* self, const char* option, const char* name, float gain, float fade_s, uint32_t loop);
  void (*music_stop)(void* self, float fade_s);
  int (*panel_view)(void* self, OsmDisplay display, uint32_t px);
  int (*ship_aboard)(void* self, OsmShip ship);
  int (*sound_playing)(void* self, uint32_t voice);
  /* API 1.3 trailing calls (33 slots) */
  OsmArchetype (*archetype_from_species)(void* self, const OsmArchetypeDesc* desc);
  uint32_t (*archetype_ready)(void* self, OsmArchetype arch);
  void (*archetype_free)(void* self, OsmArchetype arch);
  OsmClip (*clip_load)(void* self, const char* pack_id, const char* file);
  uint32_t (*actors_submit)(void* self, uint32_t frame_kind, uint32_t frame_handle, const OsmActorInstance* list, uint32_t stride, uint32_t count);
  uint32_t (*ship_walk_rooms)(void* self, OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most);
  uint32_t (*ship_walk_edges)(void* self, OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most);
  uint32_t (*ship_walk_spots)(void* self, OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most);
  uint32_t (*ship_floor_sample)(void* self, OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out);
  uint32_t (*ship_roster)(void* self, OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most);
  uint32_t (*city_info)(void* self, OsmCityInfo* out);
  uint32_t (*city_buildings)(void* self, OsmBuildingInfo* out, uint32_t stride, uint32_t most);
  uint32_t (*world_roads)(void* self, OsmRoadSegment* out, uint32_t stride, uint32_t most);
  uint32_t (*city_fences)(void* self, OsmFenceSegment* out, uint32_t stride, uint32_t most);
  uint32_t (*building_walk_rooms)(void* self, OsmBuilding building, OsmWalkRoom* out, uint32_t stride, uint32_t most);
  uint32_t (*building_walk_edges)(void* self, OsmBuilding building, OsmWalkEdge* out, uint32_t stride, uint32_t most);
  uint32_t (*building_walk_spots)(void* self, OsmBuilding building, OsmWalkSpot* out, uint32_t stride, uint32_t most);
  uint32_t (*building_parts_tagged)(void* self, OsmBuilding building, const char* tag, OsmTaggedPart* out, uint32_t stride, uint32_t most);
  uint32_t (*world_surface_sample)(void* self, const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out);
  uint32_t (*world_frame)(void* self, OsmWorldFrame* out);
  uint32_t (*server_actors)(void* self, OsmServerActor* out, uint32_t stride, uint32_t most);
  uint32_t (*server_actor_cue)(void* self, uint32_t atom_id, const OsmActorCue* cue);
  uint32_t (*server_walker_mode)(void* self, uint32_t mode);
  uint32_t (*player_view)(void* self, OsmPlayerView* out);
  uint32_t (*speech_bubble)(void* self, uint32_t actor_id, const char* text, float duration_s, uint32_t style);
  void (*ui_prompt)(void* self, uint32_t actor_id, const char* key_label, const char* text);
  uint32_t (*ui_card_open)(void* self, const OsmDialogueCard* card);
  void (*ui_card_close)(void* self);
  uint32_t (*store_get)(void* self, const char* key, uint8_t* out, uint32_t most);
  uint32_t (*store_set)(void* self, const char* key, const uint8_t* data, uint32_t len);
  uint32_t (*store_del)(void* self, const char* key);
  uint32_t (*store_list)(void* self, const char* prefix, char* out, uint32_t stride, uint32_t most);
  uint32_t (*sound_play_in)(void* self, OsmSound sound, uint32_t frame_kind, uint32_t frame_handle, const float at[3], float gain, float pitch, uint32_t flags);
  uint32_t (*empire_person_name)(void* self, uint32_t empire_id, uint32_t seed, uint32_t sex, char* out, uint32_t most);
} OsmHost;

typedef struct OsmMod {
  uint32_t size;    /* the host sets it to its own; the mod fills in no more than that */
  uint32_t version; /* OSM_API_VERSION the mod was built with */
  int (*start)(void);
  void (*stop)(void);
  void (*display_open)(OsmDisplay display, const OsmDisplayInfo* info);
  void (*display_close)(OsmDisplay display);
  void (*display_draw)(OsmDisplay display, double seconds);
  void (*event)(OsmShip ship, const OsmEvent* event);
  /* API 1.1 trailing callback */
  void (*ship_draw)(OsmShip ship, double seconds);
  /* API 1.3 trailing callbacks */
  void (*world_tick)(double seconds);
  void (*building_draw)(OsmBuilding building, double seconds);
} OsmMod;

#if defined(_WIN32)
#define OSM_EXPORT __declspec(dllexport)
#else
#define OSM_EXPORT __attribute__((visibility("default")))
#endif

/* 0: the host is older than the mod, or of another major version; then nothing is filled in. The host's table stays where it is
 * for as long as the mod is loaded. */
OSM_EXPORT int osm_mod_entry(const OsmHost* host, OsmMod* mod);
typedef int (*OsmModEntry)(const OsmHost* host, OsmMod* mod);

extern const OsmHost* osm_host;

static inline void osm_log(const char* text) { osm_host->log(osm_host->self, text); }
static inline int osm_aboard(OsmDisplay display) { return osm_host->aboard(osm_host->self, display); }
static inline int osm_viewer(OsmDisplay display, float eye[3]) { return osm_host->viewer(osm_host->self, display, eye); }
static inline int osm_ship_state(OsmShip ship, OsmShipState* out) {
  out->size = (uint32_t)sizeof *out;
  return osm_host->ship_state(osm_host->self, ship, out);
}
static inline uint32_t osm_systems(OsmShip ship, OsmSystem* out, uint32_t stride, uint32_t most) { return osm_host->systems(osm_host->self, ship, out, stride, most); }
static inline uint32_t osm_stations(OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most) { return osm_host->stations(osm_host->self, ship, out, stride, most); }
static inline uint32_t osm_contacts(OsmShip ship, OsmContact* out, uint32_t stride, uint32_t most) { return osm_host->contacts(osm_host->self, ship, out, stride, most); }
static inline uint32_t osm_contacts_source(OsmShip ship) { return osm_host->contacts_source(osm_host->self, ship); }
static inline uint32_t osm_ship_triangles(OsmShip ship, uint32_t first, float* xyz, uint32_t most) { return osm_host->ship_triangles(osm_host->self, ship, first, xyz, most); }
static inline int osm_option(const char* id, char* out, uint32_t most) { return osm_host->option(osm_host->self, id, out, most); }
static inline void osm_pace(OsmDisplay display, uint32_t times_a_second) { osm_host->pace(osm_host->self, display, times_a_second); }
static inline void osm_panel_begin(OsmDisplay display, uint32_t rgba) { osm_host->panel_begin(osm_host->self, display, rgba); }
static inline void osm_panel_rect(float x, float y, float w, float h, float radius, uint32_t rgba) { osm_host->panel_rect(osm_host->self, x, y, w, h, radius, rgba); }
static inline void osm_panel_line(float x1, float y1, float x2, float y2, float width, uint32_t rgba) { osm_host->panel_line(osm_host->self, x1, y1, x2, y2, width, rgba); }
static inline void osm_panel_shape(const float* xy, uint32_t points, uint32_t rgba) { osm_host->panel_shape(osm_host->self, xy, points, rgba); }
static inline void osm_panel_text(float x, float y, float size, uint32_t align, uint32_t rgba, const char* text) { osm_host->panel_text(osm_host->self, x, y, size, align, rgba, text); }
static inline void osm_panel_pixels(uint32_t w, uint32_t h, const uint8_t* rgba) { osm_host->panel_pixels(osm_host->self, w, h, rgba); }
static inline void osm_panel_end(void) { osm_host->panel_end(osm_host->self); }
static inline void osm_scene_begin(OsmDisplay display) { osm_host->scene_begin(osm_host->self, display); }
static inline void osm_scene_lines(const float* xyz, uint32_t points, float width_px, uint32_t rgba) { osm_host->scene_lines(osm_host->self, xyz, points, width_px, rgba); }
static inline void osm_scene_points(const float* xyz, uint32_t points, float size_px, uint32_t rgba) { osm_host->scene_points(osm_host->self, xyz, points, size_px, rgba); }
static inline void osm_scene_mesh(const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba) { osm_host->scene_mesh(osm_host->self, xyz, points, triangles, indices, rgba); }
static inline void osm_scene_text(float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text) { osm_host->scene_text(osm_host->self, x, y, z, size_ft, align, rgba, text); }
static inline void osm_scene_panel(const float corner[3], const float right[3], const float up[3]) { osm_host->scene_panel(osm_host->self, corner, right, up); }
static inline void osm_scene_end(void) { osm_host->scene_end(osm_host->self); }
static inline void osm_ship_pace(OsmShip ship, uint32_t times_a_second) { if (osm_host->ship_pace) osm_host->ship_pace(osm_host->self, ship, times_a_second); }
static inline OsmSound osm_sound_load(const char* pack_id, const char* file, uint32_t channel) { return osm_host->sound_load ? osm_host->sound_load(osm_host->self, pack_id, file, channel) : 0; }
static inline uint32_t osm_sound_play(OsmSound sound, OsmShip ship, const float at[3], float gain, float pitch, uint32_t loop) { return osm_host->sound_play ? osm_host->sound_play(osm_host->self, sound, ship, at, gain, pitch, loop) : 0; }
static inline void osm_sound_stop(uint32_t voice) { if (osm_host->sound_stop) osm_host->sound_stop(osm_host->self, voice); }
static inline void osm_sound_set(uint32_t voice, float gain, float pitch) { if (osm_host->sound_set) osm_host->sound_set(osm_host->self, voice, gain, pitch); }
static inline void osm_sound_free(OsmSound sound) { if (osm_host->sound_free) osm_host->sound_free(osm_host->self, sound); }
static inline void osm_audio_mute_stock_alert(OsmShip ship, uint32_t mask) { if (osm_host->audio_mute_stock_alert) osm_host->audio_mute_stock_alert(osm_host->self, ship, mask); }
static inline void osm_particles_emit(OsmShip ship, const OsmParticle* list, uint32_t count) { if (osm_host->particles_emit) osm_host->particles_emit(osm_host->self, ship, list, count); }
static inline void osm_ship_scene_begin(OsmShip ship) { if (osm_host->ship_scene_begin) osm_host->ship_scene_begin(osm_host->self, ship); }
static inline void osm_ship_scene_lines(const float* xyz, uint32_t points, float width_px, uint32_t rgba) { if (osm_host->ship_scene_lines) osm_host->ship_scene_lines(osm_host->self, xyz, points, width_px, rgba); }
static inline void osm_ship_scene_points(const float* xyz, uint32_t points, float size_px, uint32_t rgba) { if (osm_host->ship_scene_points) osm_host->ship_scene_points(osm_host->self, xyz, points, size_px, rgba); }
static inline void osm_ship_scene_mesh(const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba) { if (osm_host->ship_scene_mesh) osm_host->ship_scene_mesh(osm_host->self, xyz, points, triangles, indices, rgba); }
static inline void osm_ship_scene_text(float x, float y, float z, float size_ft, uint32_t align, uint32_t rgba, const char* text) { if (osm_host->ship_scene_text) osm_host->ship_scene_text(osm_host->self, x, y, z, size_ft, align, rgba, text); }
static inline void osm_ship_scene_end(void) { if (osm_host->ship_scene_end) osm_host->ship_scene_end(osm_host->self); }
static inline void osm_light_set(OsmShip ship, uint32_t slot, const OsmLight* light) { if (osm_host->light_set) osm_host->light_set(osm_host->self, ship, slot, light); }
static inline void osm_light_clear(OsmShip ship, uint32_t slot) { if (osm_host->light_clear) osm_host->light_clear(osm_host->self, ship, slot); }
static inline void osm_room_light_scale(OsmShip ship, const char* room_name, float r, float g, float b) { if (osm_host->room_light_scale) osm_host->room_light_scale(osm_host->self, ship, room_name, r, g, b); }
static inline uint32_t osm_parts_tagged(OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) { return osm_host->parts_tagged ? osm_host->parts_tagged(osm_host->self, ship, prefix, out, stride, most) : 0; }
static inline void osm_part_hide(OsmShip ship, uint16_t part_id, uint32_t hidden) { if (osm_host->part_hide) osm_host->part_hide(osm_host->self, ship, part_id, hidden); }
static inline OsmMesh osm_part_mesh_of(OsmShip ship, uint16_t part_id) { return osm_host->part_mesh_of ? osm_host->part_mesh_of(osm_host->self, ship, part_id) : 0; }
static inline OsmMesh osm_mesh_create(const OsmMeshDesc* desc) { return osm_host->mesh_create ? osm_host->mesh_create(osm_host->self, desc) : 0; }
static inline void osm_mesh_free(OsmMesh mesh) { if (osm_host->mesh_free) osm_host->mesh_free(osm_host->self, mesh); }
static inline void osm_draw_mesh(OsmShip ship, OsmMesh mesh, const float mat4[16], uint32_t tint_rgba, float emissive) { if (osm_host->draw_mesh) osm_host->draw_mesh(osm_host->self, ship, mesh, mat4, tint_rgba, emissive); }
static inline uint32_t osm_pack_list(const char* pack_type, char* out, uint32_t stride, uint32_t most) { return osm_host->pack_list ? osm_host->pack_list(osm_host->self, pack_type, out, stride, most) : 0; }
static inline uint32_t osm_pack_file(const char* pack_id, const char* file, uint8_t* out, uint32_t most) { return osm_host->pack_file ? osm_host->pack_file(osm_host->self, pack_id, file, out, most) : 0; }
static inline uint32_t osm_image_decode(const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h, uint8_t* out_rgba, uint32_t max_bytes) { return osm_host->image_decode ? osm_host->image_decode(osm_host->self, data, len, out_w, out_h, out_rgba, max_bytes) : 0; }
static inline uint32_t osm_rooms(OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most) { return osm_host->rooms ? osm_host->rooms(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_repair_needs(OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most) { return osm_host->repair_needs ? osm_host->repair_needs(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_shots(OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most) { return osm_host->shots ? osm_host->shots(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_weapons(OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most) { return osm_host->weapons ? osm_host->weapons(osm_host->self, ship, out, stride, most) : 0; }
static inline int osm_where(OsmWhere* out) {
  out->size = (uint32_t)sizeof *out;
  return osm_host->where ? osm_host->where(osm_host->self, out) : 0;
}
static inline uint32_t osm_map_version(void) { return osm_host->map_version ? osm_host->map_version(osm_host->self) : 0; }
static inline uint32_t osm_map_stars(OsmMapStar* out, uint32_t stride, uint32_t most) { return osm_host->map_stars ? osm_host->map_stars(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_map_lanes(OsmMapLane* out, uint32_t stride, uint32_t most) { return osm_host->map_lanes ? osm_host->map_lanes(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_map_route(OsmShip ship, uint32_t* star_ids, uint32_t most) { return osm_host->map_route ? osm_host->map_route(osm_host->self, ship, star_ids, most) : 0; }
static inline int osm_map_here(OsmShip ship, float at[3], uint32_t* selected_star) { return osm_host->map_here ? osm_host->map_here(osm_host->self, ship, at, selected_star) : 0; }
static inline int osm_map_galaxy(uint32_t* w, uint32_t* h, float* radius_pc, float* core_pc, uint8_t* rgba, uint32_t max_bytes) { return osm_host->map_galaxy ? osm_host->map_galaxy(osm_host->self, w, h, radius_pc, core_pc, rgba, max_bytes) : 0; }
static inline uint32_t osm_files(const char* option, char* names, uint32_t stride, uint32_t most) { return osm_host->files ? osm_host->files(osm_host->self, option, names, stride, most) : 0; }
static inline uint32_t osm_file_read(const char* option, const char* name, uint32_t offset, uint8_t* out, uint32_t most) { return osm_host->file_read ? osm_host->file_read(osm_host->self, option, name, offset, out, most) : 0; }
static inline int osm_music_play(const char* option, const char* name, float gain, float fade_s, uint32_t loop) { return osm_host->music_play ? osm_host->music_play(osm_host->self, option, name, gain, fade_s, loop) : 0; }
static inline void osm_music_stop(float fade_s) { if (osm_host->music_stop) osm_host->music_stop(osm_host->self, fade_s); }
static inline int osm_panel_view(OsmDisplay display, uint32_t px) { return osm_host->panel_view ? osm_host->panel_view(osm_host->self, display, px) : 0; }
static inline int osm_ship_aboard(OsmShip ship) { return osm_host->ship_aboard ? osm_host->ship_aboard(osm_host->self, ship) : 0; }
static inline int osm_sound_playing(uint32_t voice) { return osm_host->sound_playing ? osm_host->sound_playing(osm_host->self, voice) : 0; }
static inline OsmArchetype osm_archetype_from_species(const OsmArchetypeDesc* desc) { return osm_host->archetype_from_species ? osm_host->archetype_from_species(osm_host->self, desc) : 0; }
static inline uint32_t osm_archetype_ready(OsmArchetype arch) { return osm_host->archetype_ready ? osm_host->archetype_ready(osm_host->self, arch) : 0; }
static inline void osm_archetype_free(OsmArchetype arch) { if (osm_host->archetype_free) osm_host->archetype_free(osm_host->self, arch); }
static inline OsmClip osm_clip_load(const char* pack_id, const char* file) { return osm_host->clip_load ? osm_host->clip_load(osm_host->self, pack_id, file) : 0; }
static inline uint32_t osm_actors_submit(uint32_t frame_kind, uint32_t frame_handle, const OsmActorInstance* list, uint32_t stride, uint32_t count) { return osm_host->actors_submit ? osm_host->actors_submit(osm_host->self, frame_kind, frame_handle, list, stride, count) : 0; }
static inline uint32_t osm_ship_walk_rooms(OsmShip ship, OsmWalkRoom* out, uint32_t stride, uint32_t most) { return osm_host->ship_walk_rooms ? osm_host->ship_walk_rooms(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_ship_walk_edges(OsmShip ship, OsmWalkEdge* out, uint32_t stride, uint32_t most) { return osm_host->ship_walk_edges ? osm_host->ship_walk_edges(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_ship_walk_spots(OsmShip ship, OsmWalkSpot* out, uint32_t stride, uint32_t most) { return osm_host->ship_walk_spots ? osm_host->ship_walk_spots(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_ship_floor_sample(OsmShip ship, const float at[3], const float up[3], OsmFloorSample* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host->ship_floor_sample ? osm_host->ship_floor_sample(osm_host->self, ship, at, up, out) : 0;
}
static inline uint32_t osm_ship_roster(OsmShip ship, OsmRosterEntry* out, uint32_t stride, uint32_t most) { return osm_host->ship_roster ? osm_host->ship_roster(osm_host->self, ship, out, stride, most) : 0; }
static inline uint32_t osm_city_info(OsmCityInfo* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host->city_info ? osm_host->city_info(osm_host->self, out) : 0;
}
static inline uint32_t osm_city_buildings(OsmBuildingInfo* out, uint32_t stride, uint32_t most) { return osm_host->city_buildings ? osm_host->city_buildings(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_world_roads(OsmRoadSegment* out, uint32_t stride, uint32_t most) { return osm_host->world_roads ? osm_host->world_roads(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_city_fences(OsmFenceSegment* out, uint32_t stride, uint32_t most) { return osm_host->city_fences ? osm_host->city_fences(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_building_walk_rooms(OsmBuilding building, OsmWalkRoom* out, uint32_t stride, uint32_t most) { return osm_host->building_walk_rooms ? osm_host->building_walk_rooms(osm_host->self, building, out, stride, most) : 0; }
static inline uint32_t osm_building_walk_edges(OsmBuilding building, OsmWalkEdge* out, uint32_t stride, uint32_t most) { return osm_host->building_walk_edges ? osm_host->building_walk_edges(osm_host->self, building, out, stride, most) : 0; }
static inline uint32_t osm_building_walk_spots(OsmBuilding building, OsmWalkSpot* out, uint32_t stride, uint32_t most) { return osm_host->building_walk_spots ? osm_host->building_walk_spots(osm_host->self, building, out, stride, most) : 0; }
static inline uint32_t osm_building_parts_tagged(OsmBuilding building, const char* tag, OsmTaggedPart* out, uint32_t stride, uint32_t most) { return osm_host->building_parts_tagged ? osm_host->building_parts_tagged(osm_host->self, building, tag, out, stride, most) : 0; }
static inline uint32_t osm_world_surface_sample(const float at[3], float ref_alt_msl, uint32_t platform_hint, OsmSurfaceSample* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host->world_surface_sample ? osm_host->world_surface_sample(osm_host->self, at, ref_alt_msl, platform_hint, out) : 0;
}
static inline uint32_t osm_world_frame(OsmWorldFrame* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host->world_frame ? osm_host->world_frame(osm_host->self, out) : 0;
}
static inline uint32_t osm_server_actors(OsmServerActor* out, uint32_t stride, uint32_t most) { return osm_host->server_actors ? osm_host->server_actors(osm_host->self, out, stride, most) : 0; }
static inline uint32_t osm_server_actor_cue(uint32_t atom_id, const OsmActorCue* cue) { return osm_host->server_actor_cue ? osm_host->server_actor_cue(osm_host->self, atom_id, cue) : 0; }
static inline uint32_t osm_server_walker_mode(uint32_t mode) { return osm_host->server_walker_mode ? osm_host->server_walker_mode(osm_host->self, mode) : 0; }
static inline uint32_t osm_player_view(OsmPlayerView* out) {
  if (out) out->size = (uint32_t)sizeof *out;
  return osm_host->player_view ? osm_host->player_view(osm_host->self, out) : 0;
}
static inline uint32_t osm_speech_bubble(uint32_t actor_id, const char* text, float duration_s, uint32_t style) { return osm_host->speech_bubble ? osm_host->speech_bubble(osm_host->self, actor_id, text, duration_s, style) : 0; }
static inline void osm_ui_prompt(uint32_t actor_id, const char* key_label, const char* text) { if (osm_host->ui_prompt) osm_host->ui_prompt(osm_host->self, actor_id, key_label, text); }
static inline uint32_t osm_ui_card_open(const OsmDialogueCard* card) {
  if (!osm_host->ui_card_open || !card) return 0;
  OsmDialogueCard copy = *card;
  if (copy.size == 0) copy.size = (uint32_t)sizeof copy;
  return osm_host->ui_card_open(osm_host->self, &copy);
}
static inline void osm_ui_card_close(void) { if (osm_host->ui_card_close) osm_host->ui_card_close(osm_host->self); }
static inline uint32_t osm_store_get(const char* key, uint8_t* out, uint32_t most) { return osm_host->store_get ? osm_host->store_get(osm_host->self, key, out, most) : 0; }
static inline uint32_t osm_store_set(const char* key, const uint8_t* data, uint32_t len) { return osm_host->store_set ? osm_host->store_set(osm_host->self, key, data, len) : 0; }
static inline uint32_t osm_store_del(const char* key) { return osm_host->store_del ? osm_host->store_del(osm_host->self, key) : 0; }
static inline uint32_t osm_store_list(const char* prefix, char* out, uint32_t stride, uint32_t most) { return osm_host->store_list ? osm_host->store_list(osm_host->self, prefix, out, stride, most) : 0; }
static inline uint32_t osm_sound_play_in(OsmSound sound, uint32_t frame_kind, uint32_t frame_handle, const float at[3], float gain, float pitch, uint32_t flags) { return osm_host->sound_play_in ? osm_host->sound_play_in(osm_host->self, sound, frame_kind, frame_handle, at, gain, pitch, flags) : 0; }
static inline uint32_t osm_empire_person_name(uint32_t empire_id, uint32_t seed, uint32_t sex, char* out, uint32_t most) {
  return (osm_host && osm_host->size >= (uint32_t)(offsetof(OsmHost, empire_person_name) + sizeof(void*)) && osm_host->empire_person_name)
             ? osm_host->empire_person_name(osm_host->self, empire_id, seed, sex, out, most)
             : 0;
}

#if defined(OSM_MAIN)
const OsmHost* osm_host = 0;
int osm_mod_entry(const OsmHost* host, OsmMod* mod) {
  if (host->version >> 16 != OSM_API_MAJOR || host->version < OSM_API_VERSION || host->size < sizeof(OsmHost) || mod->size < sizeof(OsmMod)) return 0;
  osm_host = host;
  mod->version = OSM_API_VERSION;
  mod->start = osm_mod_start;
  mod->stop = osm_mod_stop;
  mod->display_open = osm_display_open;
  mod->display_close = osm_display_close;
  mod->display_draw = osm_display_draw;
  mod->event = osm_event;
#if defined(OSM_HAS_SHIP_DRAW)
  mod->ship_draw = osm_ship_draw;
#else
  mod->ship_draw = 0;
#endif
#if defined(OSM_HAS_WORLD_TICK)
  mod->world_tick = osm_world_tick;
#else
  mod->world_tick = 0;
#endif
#if defined(OSM_HAS_BUILDING_DRAW)
  mod->building_draw = osm_building_draw;
#else
  mod->building_draw = 0;
#endif
  return 1;
}
#endif

#endif

#ifdef __cplusplus
}
#endif

#endif
