// SPDX-License-Identifier: MIT
// Animated 3D ship parts, custom model rigs, and part-anchored dynamic lights (API 1.3).
// Parses #osm1-anim-..., #osm1-light-..., and #osm1-model-<pack>-<id> tags independently,
// hides stock parts via osm_part_hide, transforms meshes around pivot (c/lo/hi) with smooth
// easing at 60 Hz active / 10 Hz resting, transforms linked lights by the same 4x4 matrix,
// and parses "models" packs' models.json rigs within hard budgets. Models without bones are meshes this mod draws; those with
// bones (.osmm version 2) are actors, which the host skins on the graphics card while this mod picks clips and phases.
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

#include "words.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

constexpr int kMaxShips = 8;
constexpr int kMaxAnimatedPerShip = 64;
constexpr int kMaxLightsPerShip = 16;
constexpr int kMaxTaggedQuery = 128;
constexpr int kMaxStationsQuery = 64;
constexpr int kMaxCachedRigs = 32;
constexpr int kMaxRigNodes = 64;
constexpr int kMaxPlays = 64;
constexpr int kMaxModels = 256;
constexpr int kMaxClips = 256;
constexpr int kMaxJoints = 64;
constexpr int kMaxActorsPerShip = 256;
constexpr uint32_t kJointNameBytes = 32;
constexpr uint32_t kJointRecordBytes = 124;
constexpr uint32_t kClipNameBytes = 72;
constexpr uint32_t kMaxModelsJsonBytes = 262144;
constexpr uint32_t kMaxFileBytes = 4u * 1024u * 1024u;
constexpr uint32_t kMaxPackBytes = 32u * 1024u * 1024u;
constexpr uint32_t kMaxPackTriangles = 200000u;
constexpr uint32_t kMaxRigTriangles = 50000u;
constexpr uint32_t kMaxTextureDim = 2048u;
constexpr uint32_t kMaxTextureRgbaBytes = 16u * 1024u * 1024u;

constexpr double kFadeSec = 0.25;
constexpr double kRemakeSec = 5.0;
constexpr double kSlowSec = 10.0;
constexpr double kScanIntervalSec = 2.0;
constexpr double kOptionPollSec = 1.0;
constexpr double kEaseRate = 6.0;

enum MotionKind {
  MOTION_NONE = 0,
  MOTION_SPIN,
  MOTION_SLIDE,
  MOTION_HINGE,
  MOTION_BOB,
  MOTION_PULSE
};

enum PivotKind {
  PIVOT_C = 0,
  PIVOT_LO = 1,
  PIVOT_HI = 2
};

enum TriggerKind {
  TRIG_ALWAYS = 0,
  TRIG_PWR,
  TRIG_FTL,
  TRIG_ALERT,
  TRIG_GEAR,
  TRIG_SEAT,
  TRIG_DMG
};

enum LightBehavior {
  LBEH_ON = 0,
  LBEH_PULSE,
  LBEH_FLICKER,
  LBEH_ALERT,
  LBEH_PWR,
  LBEH_FTL,
  LBEH_DMG
};

struct AnimSpec {
  bool valid = false;
  int motion = MOTION_NONE;
  int axis = 0; // 0=x, 1=y, 2=z
  int speed10 = 0;
  int range10 = 0;
  int trigger = TRIG_ALWAYS;
  int pivot = PIVOT_C;
};

struct LightSpec {
  bool valid = false;
  float rgb[3] = {};
  float rangeFt = 0.0f;
  int behavior = LBEH_ON;
  bool hasCone = false;
  float coneDeg = 0.0f;
};

struct ModelSpec {
  bool valid = false;
  char pack[48] = {};
  char id[40] = {};
  int trigger = TRIG_ALWAYS;
};

enum ModelKind {
  MODEL_NEW = 0,
  MODEL_FAILED,
  MODEL_STATIC,
  MODEL_RIG
};

enum LoopKind {
  LOOP_FILE = 0, // as the .osma says
  LOOP_ON,
  LOOP_OFF
};

// A model file with its picture, for all nodes of all ships that show it.
struct ModelAsset {
  bool used = false;
  int kind = MODEL_NEW;
  char pack[48] = {};
  char mesh[104] = {};
  char texture[104] = {};
  float emissive = 0.0f;
  bool doubleSided = false;
  float min[3] = {0.0f, 0.0f, 0.0f};
  float max[3] = {0.0f, 0.0f, 0.0f};
  OsmMesh staticMesh = 0;
  OsmArchetype archetype = 0;
  bool ready = false;
  bool pictureChecked = false;
  bool slowTold = false;
  double made = 0.0;
  int jointCount = 0;
  int clipCount = 0;
  char joints[kMaxJoints][kJointNameBytes] = {};
  char clips[kMaxPlays][kClipNameBytes] = {};
};

struct ClipAsset {
  bool used = false;
  char pack[48] = {};
  char name[kClipNameBytes] = {};
  OsmClip handle = 0;
  uint32_t frames = 0;
  float fps = 0.0f;
  bool loop = false;
  int jointCount = 0;
  char joints[kMaxJoints][kJointNameBytes] = {};
};

// What the files read from a pack add up to.
struct PackUse {
  char pack[48] = {};
  uint64_t triangles = 0;
  uint64_t bytes = 0;
};

// An entry of a rig's "clips".
struct Play {
  char name[kClipNameBytes] = {}; // empty: the first clip of each model
  int trigger = TRIG_ALWAYS;
  double speed = 0.0;
  int loop = LOOP_FILE;
  bool once = false;
  double seconds = 0.0;
};

struct TrackSlot {
  int play = 0;
  bool isHeld = false; // stands at the clip's start
  double t = 0.0;      // seconds into the clip
};

// Where the clips of one rig on one part are: `old` fades into `cur`.
struct Track {
  bool hasBegun = false;
  TrackSlot cur;
  TrackSlot old;
  double fade = 0.0;
};

struct RigNode {
  char name[40] = {};
  char parent[40] = {};
  char meshFile[104] = {};
  char textureFile[104] = {};
  int parentSlot = 0; // 0 = root, otherwise (parentIdx + 1)
  float offset[3] = {0.0f, 0.0f, 0.0f};
  float emissive = 0.0f;
  bool doubleSided = false;
  int pivot = PIVOT_C;
  AnimSpec anim;
  LightSpec light;
  int model = 0; // 0 = none, otherwise (place in gModels + 1)
};

struct CachedRig {
  bool used = false;
  bool valid = false;
  char pack[48] = {};
  char id[40] = {};
  int nodeCount = 0;
  RigNode nodes[kMaxRigNodes];
  bool hasPlays = false;
  int playCount = 0;
  Play plays[kMaxPlays];
  int16_t clipOf[kMaxRigNodes][kMaxPlays] = {}; // place in gClips, -1 = none
  bool hasBones = false;
  int loaded = 0; // nodes whose model was read
  int bound = 0;  // plays whose clips were read
};

struct PartEntry {
  bool used = false;
  uint16_t partId = 0;
  float min[3] = {};
  float max[3] = {};
  AnimSpec anim;
  LightSpec light;
  ModelSpec model;
  bool hidden = false;
  OsmMesh mesh = 0;
  int rigSlot = 0; // 0 = none, otherwise (rigIdx + 1)
  float weight = 0.0f;
  double phase = 0.0; // deg for spin, cycles for others
  double nodePhase[kMaxRigNodes] = {};
  float nodeWeight[kMaxRigNodes] = {};
  Track track;
};

struct ShipTracker {
  OsmShip ship = 0;
  bool seen = false;
  double lastSeen = 0.0;
  double lastScan = 0.0;
  double lastTick = 0.0;
  uint32_t lastPace = 0;
  int partCount = 0;
  PartEntry parts[kMaxAnimatedPerShip];
  uint32_t activeLightSlots = 0;
  bool hasActors = false;
};

struct Options {
  bool animations = true;
  bool lights = true;
  bool customModels = true;
};

Options gOpt;
double gNow = 0.0;
double gLastOptionPoll = -1e9;
ShipTracker gShips[kMaxShips];
CachedRig gRigs[kMaxCachedRigs];
ModelAsset gModels[kMaxModels];
ClipAsset gClips[kMaxClips];
PackUse gPackUse[kMaxCachedRigs];
OsmActorInstance gActors[kMaxActorsPerShip];
int gActorCount = 0;
int gLoadsLeft = 0; // files of rigs with bones that this draw may still read
alignas(8) uint8_t gFileBuf[kMaxFileBytes];
uint8_t gPictureBuf[kMaxFileBytes];
uint8_t gRgbaBuf[kMaxTextureRgbaBytes];

bool evalTrigger(int trig, bool hasState, const OsmShipState& state, bool anySeated);

void clearFiles() {
  for (CachedRig& rig : gRigs) rig.used = false;
  for (ModelAsset& a : gModels) a.used = false, a.staticMesh = 0, a.archetype = 0;
  for (ClipAsset& c : gClips) c.used = false;
  for (PackUse& u : gPackUse) u = PackUse{};
}

// ---------------------------------------------------------------- String helpers

void copyStr(char* dst, size_t dstSize, const char* src) {
  if (!dstSize) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  size_t len = strlen(src);
  if (len >= dstSize) len = dstSize - 1;
  memcpy(dst, src, len);
  dst[len] = '\0';
}

bool isLowerAlphaNum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool isLowerAlpha(char c) {
  return c >= 'a' && c <= 'z';
}

// Rig ID rule: ^[a-z][a-z0-9_]{0,31}$ (no hyphens).
bool isValidRigId(const char* id) {
  if (!id) return false;
  size_t idLen = strlen(id);
  if (idLen < 1 || idLen > 32 || !isLowerAlpha(id[0])) return false;
  for (size_t i = 1; i < idLen; ++i) {
    char c = id[i];
    if (!isLowerAlphaNum(c) && c != '_') return false;
  }
  return true;
}

bool isSafePackFileName(const char* name) {
  if (!name || !name[0]) return false;
  if (strstr(name, "..") != nullptr) return false;
  if (strchr(name, '/') != nullptr || strchr(name, '\\') != nullptr || strchr(name, ':') != nullptr) return false;
  return true;
}

bool parseUIntDigits(const char* s, int maxDigits, int& out) {
  if (!s || !s[0]) return false;
  int val = 0;
  int count = 0;
  while (s[count] >= '0' && s[count] <= '9') {
    if (++count > maxDigits) return false;
    val = val * 10 + (s[count - 1] - '0');
  }
  if (count == 0 || s[count] != '\0') return false;
  out = val;
  return true;
}

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

bool parseTriggerName(const char* s, int& out) {
  if (!s || !s[0]) return false;
  if (strcmp(s, "always") == 0) { out = TRIG_ALWAYS; return true; }
  if (strcmp(s, "pwr") == 0) { out = TRIG_PWR; return true; }
  if (strcmp(s, "ftl") == 0) { out = TRIG_FTL; return true; }
  if (strcmp(s, "alert") == 0) { out = TRIG_ALERT; return true; }
  if (strcmp(s, "gear") == 0) { out = TRIG_GEAR; return true; }
  if (strcmp(s, "seat") == 0) { out = TRIG_SEAT; return true; }
  if (strcmp(s, "dmg") == 0) { out = TRIG_DMG; return true; }
  return false;
}

bool parseMotionName(const char* s, int& out) {
  if (!s || !s[0]) return false;
  if (strcmp(s, "spin") == 0) { out = MOTION_SPIN; return true; }
  if (strcmp(s, "slide") == 0) { out = MOTION_SLIDE; return true; }
  if (strcmp(s, "hinge") == 0) { out = MOTION_HINGE; return true; }
  if (strcmp(s, "bob") == 0) { out = MOTION_BOB; return true; }
  if (strcmp(s, "pulse") == 0) { out = MOTION_PULSE; return true; }
  return false;
}

bool parseLightBehavior(const char* s, int& out) {
  if (!s || !s[0]) return false;
  if (strcmp(s, "on") == 0) { out = LBEH_ON; return true; }
  if (strcmp(s, "pulse") == 0) { out = LBEH_PULSE; return true; }
  if (strcmp(s, "flicker") == 0) { out = LBEH_FLICKER; return true; }
  if (strcmp(s, "alert") == 0) { out = LBEH_ALERT; return true; }
  if (strcmp(s, "pwr") == 0) { out = LBEH_PWR; return true; }
  if (strcmp(s, "ftl") == 0) { out = LBEH_FTL; return true; }
  if (strcmp(s, "dmg") == 0) { out = LBEH_DMG; return true; }
  return false;
}

void trimTrailingPunct(char* tok) {
  size_t len = strlen(tok);
  while (len > 0 && (tok[len - 1] == ',' || tok[len - 1] == ';' || tok[len - 1] == ')')) {
    tok[--len] = '\0';
  }
}

// ---------------------------------------------------------------- Independent tag parsers

// #osm1-anim-<motion>[-<axis>][-s<speed>][-r<range>][-t<trigger>][-p<pivot>]
bool parseAnimToken(const char* tok, AnimSpec& out) {
  size_t plen = strlen(words::kAnimPrefix);
  if (strncmp(tok, words::kAnimPrefix, plen) != 0) return false;
  char buf[96];
  copyStr(buf, sizeof(buf), tok + plen);
  if (!buf[0]) return false;

  char* segs[8] = {};
  int nseg = 0;
  char* p = buf;
  while (p && nseg < 8) {
    segs[nseg++] = p;
    char* dash = strchr(p, '-');
    if (!dash) break;
    *dash = '\0';
    p = dash + 1;
  }
  if (nseg == 0) return false;

  AnimSpec spec{};
  spec.axis = 2;
  spec.speed10 = 10;
  spec.range10 = 10;
  if (!parseMotionName(segs[0], spec.motion)) return false;

  bool seenAxis = false, seenSpeed = false, seenRange = false, seenTrig = false, seenPivot = false;
  for (int i = 1; i < nseg; ++i) {
    const char* s = segs[i];
    if (!s[0]) return false;
    if (strcmp(s, "x") == 0 || strcmp(s, "y") == 0 || strcmp(s, "z") == 0) {
      if (seenAxis) return false;
      seenAxis = true;
      spec.axis = (s[0] == 'x') ? 0 : (s[0] == 'y') ? 1 : 2;
    } else if (s[0] == 's' && isdigit(static_cast<unsigned char>(s[1]))) {
      if (seenSpeed) return false;
      int v = 0;
      if (!parseUIntDigits(s + 1, 4, v) || v > 9999) return false;
      seenSpeed = true;
      spec.speed10 = v;
    } else if (s[0] == 'r' && isdigit(static_cast<unsigned char>(s[1]))) {
      if (seenRange) return false;
      int v = 0;
      if (!parseUIntDigits(s + 1, 4, v) || v > 9999) return false;
      seenRange = true;
      spec.range10 = v;
    } else if (s[0] == 't' && s[1]) {
      if (seenTrig) return false;
      if (!parseTriggerName(s + 1, spec.trigger)) return false;
      seenTrig = true;
    } else if (s[0] == 'p' && s[1]) {
      if (seenPivot) return false;
      if (strcmp(s + 1, "c") == 0) spec.pivot = PIVOT_C;
      else if (strcmp(s + 1, "lo") == 0) spec.pivot = PIVOT_LO;
      else if (strcmp(s + 1, "hi") == 0) spec.pivot = PIVOT_HI;
      else return false;
      seenPivot = true;
    } else {
      return false;
    }
  }
  spec.valid = true;
  out = spec;
  return true;
}

// #osm1-light-<hexrgb>[-r<range_ft>][-b<behavior>][-c<cone_deg>]
bool parseLightToken(const char* tok, LightSpec& out) {
  size_t plen = strlen(words::kLightPrefix);
  if (strncmp(tok, words::kLightPrefix, plen) != 0) return false;
  char buf[96];
  copyStr(buf, sizeof(buf), tok + plen);
  if (!buf[0]) return false;

  char* segs[6] = {};
  int nseg = 0;
  char* p = buf;
  while (p && nseg < 6) {
    segs[nseg++] = p;
    char* dash = strchr(p, '-');
    if (!dash) break;
    *dash = '\0';
    p = dash + 1;
  }
  if (nseg == 0 || strlen(segs[0]) != 6) return false;

  LightSpec spec{};
  spec.rangeFt = 20.0f;
  for (int c = 0; c < 3; ++c) {
    int hi = hexVal(segs[0][c * 2]);
    int lo = hexVal(segs[0][c * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    spec.rgb[c] = static_cast<float>(hi * 16 + lo) / 255.0f;
  }

  bool seenRange = false, seenBeh = false, seenCone = false;
  for (int i = 1; i < nseg; ++i) {
    const char* s = segs[i];
    if (s[0] == 'r' && isdigit(static_cast<unsigned char>(s[1]))) {
      if (seenRange) return false;
      int v = 0;
      if (!parseUIntDigits(s + 1, 3, v) || v < 1 || v > 500) return false;
      seenRange = true;
      spec.rangeFt = static_cast<float>(v);
    } else if (s[0] == 'b' && s[1]) {
      if (seenBeh) return false;
      if (!parseLightBehavior(s + 1, spec.behavior)) return false;
      seenBeh = true;
    } else if (s[0] == 'c' && isdigit(static_cast<unsigned char>(s[1]))) {
      if (seenCone) return false;
      int v = 0;
      if (!parseUIntDigits(s + 1, 2, v) || v < 1 || v > 89) return false;
      seenCone = true;
      spec.hasCone = true;
      spec.coneDeg = static_cast<float>(v);
    } else {
      return false;
    }
  }
  spec.valid = true;
  out = spec;
  return true;
}

// #osm1-model-<pack>-<id>[-t<trigger>]
bool parseModelToken(const char* tok, ModelSpec& out) {
  size_t plen = strlen(words::kModelPrefix);
  if (strncmp(tok, words::kModelPrefix, plen) != 0) return false;
  char buf[128];
  copyStr(buf, sizeof(buf), tok + plen);

  char* dash = strchr(buf, '-');
  if (!dash) return false;
  *dash = '\0';
  const char* pack = buf;
  char* rest = dash + 1;

  // Validate pack id: ^[a-z][a-z0-9]{1,39}$ (no hyphens).
  size_t packLen = strlen(pack);
  if (packLen < 2 || packLen > 40 || !isLowerAlpha(pack[0])) return false;
  for (size_t i = 1; i < packLen; ++i) {
    if (!isLowerAlphaNum(pack[i])) return false;
  }

  // Optional trailing -t<trigger> (unknown trigger rejects the token)
  int trig = TRIG_ALWAYS;
  char* lastDash = strrchr(rest, '-');
  if (lastDash && lastDash[1] == 't' && lastDash[2]) {
    int parsed = TRIG_ALWAYS;
    if (!parseTriggerName(lastDash + 2, parsed)) return false;
    trig = parsed;
    *lastDash = '\0';
  }

  // Validate rig id: ^[a-z][a-z0-9_]{0,31}$ (no hyphens, matching tags.cpp and mod_tags.rs)
  if (!isValidRigId(rest)) return false;

  out = ModelSpec{};
  out.valid = true;
  copyStr(out.pack, sizeof(out.pack), pack);
  copyStr(out.id, sizeof(out.id), rest);
  out.trigger = trig;
  return true;
}

void parseGroupTags(const char* group, AnimSpec& anim, LightSpec& light, ModelSpec& model) {
  anim = AnimSpec{};
  light = LightSpec{};
  model = ModelSpec{};
  if (!group || !group[0]) return;

  const char* p = group;
  while (*p) {
    while (*p && isspace(static_cast<unsigned char>(*p))) ++p;
    if (!*p) break;
    const char* start = p;
    while (*p && !isspace(static_cast<unsigned char>(*p))) ++p;
    size_t len = static_cast<size_t>(p - start);
    if (len >= 128) continue;
    char tok[128];
    memcpy(tok, start, len);
    tok[len] = '\0';
    trimTrailingPunct(tok);

    if (!anim.valid) parseAnimToken(tok, anim);
    if (!light.valid) parseLightToken(tok, light);
    if (!model.valid) parseModelToken(tok, model);
  }
}

// ---------------------------------------------------------------- Column-major 4x4 math

void matIdentity(float m[16]) {
  memset(m, 0, sizeof(float) * 16);
  m[0] = m[5] = m[10] = m[15] = 1.0f;
}

void matMul(const float a[16], const float b[16], float out[16]) {
  float r[16];
  for (int col = 0; col < 4; ++col) {
    for (int row = 0; row < 4; ++row) {
      r[col * 4 + row] =
          a[0 * 4 + row] * b[col * 4 + 0] +
          a[1 * 4 + row] * b[col * 4 + 1] +
          a[2 * 4 + row] * b[col * 4 + 2] +
          a[3 * 4 + row] * b[col * 4 + 3];
    }
  }
  memcpy(out, r, sizeof(r));
}

void matTranslate(float m[16], float x, float y, float z) {
  matIdentity(m);
  m[12] = x;
  m[13] = y;
  m[14] = z;
}

void matScale(float m[16], float sx, float sy, float sz) {
  matIdentity(m);
  m[0] = sx;
  m[5] = sy;
  m[10] = sz;
}

void matRotateAxis(float m[16], int axis, float rad) {
  matIdentity(m);
  float c = cosf(rad);
  float s = sinf(rad);
  if (axis == 0) {
    m[5] = c;  m[6] = s;
    m[9] = -s; m[10] = c;
  } else if (axis == 1) {
    m[0] = c;  m[2] = -s;
    m[8] = s;  m[10] = c;
  } else {
    m[0] = c;  m[1] = s;
    m[4] = -s; m[5] = c;
  }
}

void matTransformPoint(const float m[16], const float in[3], float out[3]) {
  out[0] = m[0] * in[0] + m[4] * in[1] + m[8] * in[2] + m[12];
  out[1] = m[1] * in[0] + m[5] * in[1] + m[9] * in[2] + m[13];
  out[2] = m[2] * in[0] + m[6] * in[1] + m[10] * in[2] + m[14];
}

void matTransformDir(const float m[16], const float in[3], float out[3]) {
  float x = m[0] * in[0] + m[4] * in[1] + m[8] * in[2];
  float y = m[1] * in[0] + m[5] * in[1] + m[9] * in[2];
  float z = m[2] * in[0] + m[6] * in[1] + m[10] * in[2];
  float len = sqrtf(x * x + y * y + z * z);
  if (len > 1e-6f) {
    out[0] = x / len;
    out[1] = y / len;
    out[2] = z / len;
  } else {
    out[0] = 0.0f;
    out[1] = 1.0f;
    out[2] = 0.0f;
  }
}

void computePivot(const float min[3], const float max[3], int motion, int axis, int pivot, float out[3]) {
  out[0] = (min[0] + max[0]) * 0.5f;
  out[1] = (min[1] + max[1]) * 0.5f;
  out[2] = (min[2] + max[2]) * 0.5f;
  if (motion == MOTION_HINGE) {
    if (axis == 0) {
      if (pivot == PIVOT_LO) {
        out[1] = min[1];
        out[2] = min[2];
      } else if (pivot == PIVOT_HI) {
        out[1] = max[1];
        out[2] = max[2];
      }
    } else if (axis == 1) {
      if (pivot == PIVOT_LO) {
        out[0] = min[0];
        out[2] = min[2];
      } else if (pivot == PIVOT_HI) {
        out[0] = max[0];
        out[2] = max[2];
      }
    } else if (axis == 2) {
      if (pivot == PIVOT_LO) {
        out[0] = min[0];
        out[1] = min[1];
      } else if (pivot == PIVOT_HI) {
        out[0] = max[0];
        out[1] = max[1];
      }
    }
  } else if (axis >= 0 && axis < 3) {
    if (pivot == PIVOT_LO) out[axis] = min[axis];
    else if (pivot == PIVOT_HI) out[axis] = max[axis];
  }
}

bool isDeployMotion(const AnimSpec& anim) {
  return (anim.motion == MOTION_HINGE || anim.motion == MOTION_SLIDE) && anim.trigger != TRIG_ALWAYS;
}

double wrapDegSigned(double deg) {
  double r = fmod(deg + 180.0, 360.0);
  if (r < 0.0) r += 360.0;
  return r - 180.0;
}

void buildAnimMatrix(const AnimSpec& anim, const float pivot[3], float weight, double phase, float out[16]) {
  if (!anim.valid || (weight <= 0.0005f && fabs(phase) <= 0.0005)) {
    matIdentity(out);
    return;
  }
  float op[16];
  matIdentity(op);
  switch (anim.motion) {
  case MOTION_SPIN:
    // phase is degrees for spin
    matRotateAxis(op, anim.axis, static_cast<float>(phase * kDegToRad));
    break;
  case MOTION_HINGE: {
    // range is degrees (r / 10.0)
    float rangeDeg = static_cast<float>(anim.range10) * 0.1f;
    float angleDeg = 0.0f;
    if (anim.trigger != TRIG_ALWAYS) {
      float u = static_cast<float>(phase);
      if (u < 0.0f) u = 0.0f;
      if (u > 1.0f) u = 1.0f;
      float e = u * u * (3.0f - 2.0f * u);
      angleDeg = rangeDeg * e;
    } else {
      angleDeg = rangeDeg * sinf(static_cast<float>(phase * 2.0 * kPi)) * weight;
    }
    matRotateAxis(op, anim.axis, static_cast<float>(angleDeg * kDegToRad));
    break;
  }
  case MOTION_SLIDE: {
    // range is feet (r / 10.0)
    float rangeFt = static_cast<float>(anim.range10) * 0.1f;
    float disp = 0.0f;
    if (anim.trigger != TRIG_ALWAYS) {
      float u = static_cast<float>(phase);
      if (u < 0.0f) u = 0.0f;
      if (u > 1.0f) u = 1.0f;
      float e = u * u * (3.0f - 2.0f * u);
      disp = rangeFt * e;
    } else {
      disp = rangeFt * sinf(static_cast<float>(phase * 2.0 * kPi)) * weight;
    }
    float t[3] = {0.0f, 0.0f, 0.0f};
    t[anim.axis] = disp;
    matTranslate(op, t[0], t[1], t[2]);
    break;
  }
  case MOTION_BOB: {
    // range is feet (r / 10.0)
    float rangeFt = static_cast<float>(anim.range10) * 0.1f;
    float disp = rangeFt * sinf(static_cast<float>(phase * 2.0 * kPi)) * weight;
    float t[3] = {0.0f, 0.0f, 0.0f};
    t[anim.axis] = disp;
    matTranslate(op, t[0], t[1], t[2]);
    break;
  }
  case MOTION_PULSE: {
    // range is percent (r / 10.0)
    float pct = static_cast<float>(anim.range10) * 0.001f; // (r/10)/100
    float s = 1.0f + pct * sinf(static_cast<float>(phase * 2.0 * kPi)) * weight;
    matScale(op, s, s, s);
    break;
  }
  default:
    matIdentity(out);
    return;
  }

  float tTo[16], tFrom[16], tmp[16];
  matTranslate(tTo, pivot[0], pivot[1], pivot[2]);
  matTranslate(tFrom, -pivot[0], -pivot[1], -pivot[2]);
  matMul(tTo, op, tmp);
  matMul(tmp, tFrom, out);
}

// Returns true if the part is still animating or easing back to identity.
bool stepAnim(const AnimSpec& anim, bool active, double dt, float& weight, double& phase) {
  if (!anim.valid) {
    weight = 0.0f;
    phase = 0.0;
    return false;
  }
  if (isDeployMotion(anim)) {
    double rate = static_cast<double>(anim.speed10) * 0.1;
    if (rate < 0.1) rate = 0.1;
    double u = phase + (active ? rate : -rate) * dt;
    if (u < 0.0) u = 0.0;
    if (u > 1.0) u = 1.0;
    phase = u;
    weight = static_cast<float>(u);
    if (!active && u <= 0.0005) {
      phase = 0.0;
      weight = 0.0f;
      return false;
    }
    return true;
  }
  float target = active ? 1.0f : 0.0f;
  float alpha = 1.0f - static_cast<float>(exp(-dt * kEaseRate));
  weight += (target - weight) * alpha;

  if (anim.motion == MOTION_SPIN) {
    // Frozen unit table: spin speed is s integer tenths -> 1.0 deg/s per tick (s90 = 90.0 deg/s).
    double degPerSec = static_cast<double>(anim.speed10);
    if (active) {
      phase = fmod(phase + degPerSec * static_cast<double>(weight) * dt, 360.0);
      return true;
    }
    double err = wrapDegSigned(phase);
    phase = err * static_cast<double>(1.0f - alpha);
    if (weight < 0.002f && fabs(phase) < 0.05) {
      weight = 0.0f;
      phase = 0.0;
      return false;
    }
    return true;
  }

  // slide / hinge / bob / pulse: speed = s / 10.0 cycles/s
  double cycPerSec = static_cast<double>(anim.speed10) * 0.1;
  if (active) {
    phase = fmod(phase + cycPerSec * static_cast<double>(weight) * dt, 1000.0);
    return true;
  }
  if (weight < 0.002f) {
    weight = 0.0f;
    phase = 0.0;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- Minimal JSON parser for models.json

const char* skipWs(const char* p, const char* end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  return p;
}

bool parseJsonString(const char*& p, const char* end, char* out, size_t outSize) {
  p = skipWs(p, end);
  if (p >= end || *p != '"') return false;
  ++p;
  size_t i = 0;
  while (p < end && *p != '"') {
    char c = *p++;
    if (c == '\\' && p < end) {
      c = *p++;
    }
    if (i + 1 < outSize) out[i++] = c;
  }
  if (p >= end || *p != '"') return false;
  ++p;
  if (outSize) out[i] = '\0';
  return true;
}

bool parseJsonNumber(const char*& p, const char* end, double& out) {
  p = skipWs(p, end);
  char buf[48];
  size_t i = 0;
  while (p < end && i + 1 < sizeof(buf) &&
         (isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E')) {
    buf[i++] = *p++;
  }
  if (i == 0) return false;
  buf[i] = '\0';
  char* eptr = nullptr;
  out = strtod(buf, &eptr);
  return eptr != buf;
}

bool parseJsonBool(const char*& p, const char* end, bool& out) {
  p = skipWs(p, end);
  if (end - p >= 4 && strncmp(p, "true", 4) == 0) { out = true; p += 4; return true; }
  if (end - p >= 5 && strncmp(p, "false", 5) == 0) { out = false; p += 5; return true; }
  return false;
}

bool skipJsonValue(const char*& p, const char* end, int depth = 0) {
  if (depth > 16) return false;
  p = skipWs(p, end);
  if (p >= end) return false;
  if (*p == '"') {
    char tmp[16];
    return parseJsonString(p, end, tmp, sizeof(tmp));
  }
  if (*p == '{') {
    ++p;
    p = skipWs(p, end);
    if (p < end && *p == '}') { ++p; return true; }
    while (p < end) {
      char k[16];
      if (!parseJsonString(p, end, k, sizeof(k))) return false;
      p = skipWs(p, end);
      if (p >= end || *p != ':') return false;
      ++p;
      if (!skipJsonValue(p, end, depth + 1)) return false;
      p = skipWs(p, end);
      if (p < end && *p == ',') { ++p; continue; }
      if (p < end && *p == '}') { ++p; return true; }
      return false;
    }
    return false;
  }
  if (*p == '[') {
    ++p;
    p = skipWs(p, end);
    if (p < end && *p == ']') { ++p; return true; }
    while (p < end) {
      if (!skipJsonValue(p, end, depth + 1)) return false;
      p = skipWs(p, end);
      if (p < end && *p == ',') { ++p; continue; }
      if (p < end && *p == ']') { ++p; return true; }
      return false;
    }
    return false;
  }
  if (isdigit(static_cast<unsigned char>(*p)) || *p == '-') {
    double v = 0;
    return parseJsonNumber(p, end, v);
  }
  if (end - p >= 4 && strncmp(p, "true", 4) == 0) { p += 4; return true; }
  if (end - p >= 5 && strncmp(p, "false", 5) == 0) { p += 5; return true; }
  if (end - p >= 4 && strncmp(p, "null", 4) == 0) { p += 4; return true; }
  return false;
}

bool parseNodeMotion(const char*& p, const char* end, AnimSpec& anim) {
  p = skipWs(p, end);
  if (p >= end || *p != '{') return false;
  ++p;
  anim = AnimSpec{};
  anim.axis = 2;
  anim.speed10 = 10;
  anim.range10 = 10;
  bool hasKind = false;
  while (p < end) {
    p = skipWs(p, end);
    if (p < end && *p == '}') { ++p; anim.valid = hasKind && anim.motion != MOTION_NONE; return true; }
    char key[32];
    if (!parseJsonString(p, end, key, sizeof(key))) return false;
    p = skipWs(p, end);
    if (p >= end || *p != ':') return false;
    ++p;
    if (strcmp(key, "kind") == 0) {
      char val[32];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      if (strcmp(val, "none") == 0) { anim.motion = MOTION_NONE; hasKind = true; }
      else if (parseMotionName(val, anim.motion)) hasKind = true;
    } else if (strcmp(key, "axis") == 0) {
      char val[8];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      anim.axis = (val[0] == 'x') ? 0 : (val[0] == 'y') ? 1 : 2;
    } else if (strcmp(key, "speed") == 0) {
      double d = 0;
      if (!parseJsonNumber(p, end, d)) return false;
      if (d < 0) d = 0;
      if (d > 1000) d = 1000;
      anim.speed10 = static_cast<int>(d * 10.0 + 0.5);
    } else if (strcmp(key, "range") == 0) {
      double d = 0;
      if (!parseJsonNumber(p, end, d)) return false;
      if (d < 0) d = 0;
      if (d > 1000) d = 1000;
      anim.range10 = static_cast<int>(d * 10.0 + 0.5);
    } else if (strcmp(key, "trigger") == 0) {
      char val[32];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      parseTriggerName(val, anim.trigger);
    } else {
      if (!skipJsonValue(p, end)) return false;
    }
    p = skipWs(p, end);
    if (p < end && *p == ',') { ++p; continue; }
    if (p < end && *p == '}') { ++p; anim.valid = hasKind && anim.motion != MOTION_NONE; return true; }
    return false;
  }
  return false;
}

bool parseNodeLight(const char*& p, const char* end, LightSpec& light) {
  p = skipWs(p, end);
  if (p >= end || *p != '{') return false;
  ++p;
  light = LightSpec{};
  bool hasColor = false, hasRange = false;
  while (p < end) {
    p = skipWs(p, end);
    if (p < end && *p == '}') { ++p; light.valid = hasColor && hasRange; return true; }
    char key[32];
    if (!parseJsonString(p, end, key, sizeof(key))) return false;
    p = skipWs(p, end);
    if (p >= end || *p != ':') return false;
    ++p;
    if (strcmp(key, "color") == 0) {
      char val[16];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      if (strlen(val) == 6) {
        bool ok = true;
        for (int c = 0; c < 3; ++c) {
          int hi = hexVal(val[c * 2]);
          int lo = hexVal(val[c * 2 + 1]);
          if (hi < 0 || lo < 0) ok = false;
          else light.rgb[c] = static_cast<float>(hi * 16 + lo) / 255.0f;
        }
        hasColor = ok;
      }
    } else if (strcmp(key, "range_ft") == 0) {
      double d = 0;
      if (!parseJsonNumber(p, end, d)) return false;
      if (d < 1.0) d = 1.0;
      if (d > 500.0) d = 500.0;
      light.rangeFt = static_cast<float>(d);
      hasRange = true;
    } else if (strcmp(key, "behavior") == 0) {
      char val[32];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      parseLightBehavior(val, light.behavior);
    } else if (strcmp(key, "cone_deg") == 0) {
      double d = 0;
      if (!parseJsonNumber(p, end, d)) return false;
      if (d >= 1.0 && d <= 89.0) {
        light.hasCone = true;
        light.coneDeg = static_cast<float>(d);
      }
    } else {
      if (!skipJsonValue(p, end)) return false;
    }
    p = skipWs(p, end);
    if (p < end && *p == ',') { ++p; continue; }
    if (p < end && *p == '}') { ++p; light.valid = hasColor && hasRange; return true; }
    return false;
  }
  return false;
}

bool parseRigNode(const char*& p, const char* end, RigNode& node) {
  p = skipWs(p, end);
  if (p >= end || *p != '{') return false;
  ++p;
  node = RigNode{};
  while (p < end) {
    p = skipWs(p, end);
    if (p < end && *p == '}') { ++p; return node.name[0] != '\0'; }
    char key[32];
    if (!parseJsonString(p, end, key, sizeof(key))) return false;
    p = skipWs(p, end);
    if (p >= end || *p != ':') return false;
    ++p;
    if (strcmp(key, "name") == 0) {
      if (!parseJsonString(p, end, node.name, sizeof(node.name))) return false;
    } else if (strcmp(key, "parent") == 0) {
      if (!parseJsonString(p, end, node.parent, sizeof(node.parent))) return false;
    } else if (strcmp(key, "mesh") == 0) {
      if (!parseJsonString(p, end, node.meshFile, sizeof(node.meshFile))) return false;
      if (!isSafePackFileName(node.meshFile)) node.meshFile[0] = '\0';
    } else if (strcmp(key, "texture") == 0) {
      if (!parseJsonString(p, end, node.textureFile, sizeof(node.textureFile))) return false;
      if (!isSafePackFileName(node.textureFile)) node.textureFile[0] = '\0';
    } else if (strcmp(key, "emissive") == 0) {
      double d = 0;
      if (!parseJsonNumber(p, end, d)) return false;
      if (d < 0.0) d = 0.0;
      if (d > 4.0) d = 4.0;
      node.emissive = static_cast<float>(d);
    } else if (strcmp(key, "double_sided") == 0) {
      if (!parseJsonBool(p, end, node.doubleSided)) return false;
    } else if (strcmp(key, "pivot") == 0) {
      char val[8];
      if (!parseJsonString(p, end, val, sizeof(val))) return false;
      if (strcmp(val, "lo") == 0) node.pivot = PIVOT_LO;
      else if (strcmp(val, "hi") == 0) node.pivot = PIVOT_HI;
      else node.pivot = PIVOT_C;
    } else if (strcmp(key, "offset") == 0) {
      p = skipWs(p, end);
      if (p >= end || *p != '[') return false;
      ++p;
      for (int i = 0; i < 3; ++i) {
        double d = 0;
        if (!parseJsonNumber(p, end, d)) return false;
        node.offset[i] = static_cast<float>(d);
        p = skipWs(p, end);
        if (i < 2) {
          if (p >= end || *p != ',') return false;
          ++p;
        }
      }
      p = skipWs(p, end);
      if (p >= end || *p != ']') return false;
      ++p;
    } else if (strcmp(key, "motion") == 0) {
      if (!parseNodeMotion(p, end, node.anim)) return false;
    } else if (strcmp(key, "light") == 0) {
      if (!parseNodeLight(p, end, node.light)) return false;
    } else {
      if (!skipJsonValue(p, end)) return false;
    }
    p = skipWs(p, end);
    if (p < end && *p == ',') { ++p; continue; }
    if (p < end && *p == '}') { ++p; return node.name[0] != '\0'; }
    return false;
  }
  return false;
}

// "swing", or { "name": "swing", "trigger": "pwr", "speed": 1, "loop": false }
bool parsePlay(const char*& p, const char* end, Play& play) {
  play = Play{};
  play.speed = 1.0;
  p = skipWs(p, end);
  if (p < end && *p == '"') {
    if (!parseJsonString(p, end, play.name, sizeof(play.name))) return false;
  } else {
    if (p >= end || *p != '{') return false;
    ++p;
    while (true) {
      p = skipWs(p, end);
      if (p < end && *p == '}') { ++p; break; }
      char key[32];
      if (!parseJsonString(p, end, key, sizeof(key))) return false;
      p = skipWs(p, end);
      if (p >= end || *p != ':') return false;
      ++p;
      if (strcmp(key, "name") == 0) {
        if (!parseJsonString(p, end, play.name, sizeof(play.name))) return false;
      } else if (strcmp(key, "trigger") == 0) {
        char val[32];
        if (!parseJsonString(p, end, val, sizeof(val)) || !parseTriggerName(val, play.trigger)) return false;
      } else if (strcmp(key, "speed") == 0) {
        if (!parseJsonNumber(p, end, play.speed) || !(play.speed > 0.0)) return false;
        if (play.speed > 100.0) play.speed = 100.0;
      } else if (strcmp(key, "loop") == 0) {
        bool loop = false;
        if (!parseJsonBool(p, end, loop)) return false;
        play.loop = loop ? LOOP_ON : LOOP_OFF;
      } else if (!skipJsonValue(p, end)) {
        return false;
      }
      p = skipWs(p, end);
      if (p < end && *p == ',') { ++p; continue; }
      if (p < end && *p == '}') { ++p; break; }
      return false;
    }
  }
  return play.name[0] != '\0';
}

bool parseModelsJsonForRig(const char* json, uint32_t len, const char* wantId, CachedRig& out) {
  if (!isValidRigId(wantId)) return false;
  const char* p = skipWs(json, json + len);
  const char* end = json + len;
  if (p >= end || *p != '{') return false;
  ++p;
  while (p < end) {
    p = skipWs(p, end);
    if (p < end && *p == '}') return false;
    char key[32];
    if (!parseJsonString(p, end, key, sizeof(key))) return false;
    p = skipWs(p, end);
    if (p >= end || *p != ':') return false;
    ++p;
    if (strcmp(key, "rigs") == 0) {
      p = skipWs(p, end);
      if (p >= end || *p != '[') return false;
      ++p;
      while (p < end) {
        p = skipWs(p, end);
        if (p < end && *p == ']') return false;
        if (p >= end || *p != '{') return false;
        ++p;
        char rigId[40] = {};
        int nodeCount = 0;
        static RigNode tempNodes[kMaxRigNodes];
        static Play tempPlays[kMaxPlays];
        bool hasPlays = false;
        int playCount = 0;
        while (p < end) {
          p = skipWs(p, end);
          if (p < end && *p == '}') { ++p; break; }
          char rkey[32];
          if (!parseJsonString(p, end, rkey, sizeof(rkey))) return false;
          p = skipWs(p, end);
          if (p >= end || *p != ':') return false;
          ++p;
          if (strcmp(rkey, "id") == 0) {
            if (!parseJsonString(p, end, rigId, sizeof(rigId))) return false;
          } else if (strcmp(rkey, "nodes") == 0) {
            p = skipWs(p, end);
            if (p >= end || *p != '[') return false;
            ++p;
            while (p < end) {
              p = skipWs(p, end);
              if (p < end && *p == ']') { ++p; break; }
              RigNode n;
              if (!parseRigNode(p, end, n)) return false;
              if (nodeCount < kMaxRigNodes) tempNodes[nodeCount++] = n;
              p = skipWs(p, end);
              if (p < end && *p == ',') { ++p; continue; }
              if (p < end && *p == ']') { ++p; break; }
              return false;
            }
          } else if (strcmp(rkey, "clips") == 0) {
            p = skipWs(p, end);
            if (p >= end || *p != '[') return false;
            ++p;
            hasPlays = true;
            while (p < end) {
              p = skipWs(p, end);
              if (p < end && *p == ']') { ++p; break; }
              Play play;
              if (!parsePlay(p, end, play)) return false;
              if (playCount < kMaxPlays) tempPlays[playCount++] = play;
              p = skipWs(p, end);
              if (p < end && *p == ',') { ++p; continue; }
              if (p < end && *p == ']') { ++p; break; }
              return false;
            }
          } else {
            if (!skipJsonValue(p, end)) return false;
          }
          p = skipWs(p, end);
          if (p < end && *p == ',') { ++p; continue; }
          if (p < end && *p == '}') { ++p; break; }
          return false;
        }
        if (isValidRigId(rigId) && strcmp(rigId, wantId) == 0 && nodeCount > 0) {
          out.nodeCount = nodeCount;
          for (int i = 0; i < nodeCount; ++i) out.nodes[i] = tempNodes[i];
          out.hasPlays = hasPlays;
          out.playCount = playCount;
          for (int i = 0; i < playCount; ++i) out.plays[i] = tempPlays[i];
          // Resolve parent indices safely (must reference an earlier node to avoid cycles).
          for (int i = 0; i < nodeCount; ++i) {
            out.nodes[i].parentSlot = 0;
            if (!out.nodes[i].parent[0]) continue;
            for (int j = 0; j < i; ++j) {
              if (strcmp(out.nodes[j].name, out.nodes[i].parent) == 0) {
                out.nodes[i].parentSlot = j + 1;
                break;
              }
            }
          }
          out.valid = true;
          return true;
        }
        p = skipWs(p, end);
        if (p < end && *p == ',') { ++p; continue; }
        if (p < end && *p == ']') return false;
      }
      return false;
    }
    if (!skipJsonValue(p, end)) return false;
    p = skipWs(p, end);
    if (p < end && *p == ',') { ++p; continue; }
    if (p < end && *p == '}') return false;
  }
  return false;
}

uint32_t readU32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t readU16LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}

float readF32LE(const uint8_t* p) {
  uint32_t v = readU32LE(p);
  float f = 0.0f;
  memcpy(&f, &v, sizeof(f));
  return f;
}

void computeMeshAabb(const float* pos, uint32_t vCount, float outMin[3], float outMax[3]) {
  if (!pos || vCount == 0) {
    outMin[0] = outMin[1] = outMin[2] = 0.0f;
    outMax[0] = outMax[1] = outMax[2] = 0.0f;
    return;
  }
  outMin[0] = outMax[0] = pos[0];
  outMin[1] = outMax[1] = pos[1];
  outMin[2] = outMax[2] = pos[2];
  for (uint32_t v = 1; v < vCount; ++v) {
    const float* p = pos + v * 3;
    for (int a = 0; a < 3; ++a) {
      if (p[a] < outMin[a]) outMin[a] = p[a];
      if (p[a] > outMax[a]) outMax[a] = p[a];
    }
  }
}

void logFile(const char* pack, const char* file, const char* what) {
  char line[320];
  snprintf(line, sizeof(line), "%s: %s %s", pack, file, what);
  osm_log(line);
}

PackUse& useOfPack(const char* pack) {
  for (PackUse& u : gPackUse) {
    if (u.pack[0] && strcmp(u.pack, pack) == 0) return u;
  }
  for (PackUse& u : gPackUse) {
    if (u.pack[0]) continue;
    copyStr(u.pack, sizeof(u.pack), pack);
    return u;
  }
  return gPackUse[kMaxCachedRigs - 1];
}

// ---------------------------------------------------------------- .osmm and .osma files

// A name of a fixed 32 bytes: 1 to 31 of them, the rest 0.
bool readJointName(const uint8_t* p, char out[kJointNameBytes]) {
  memcpy(out, p, kJointNameBytes);
  size_t len = 0;
  while (len < kJointNameBytes && out[len]) ++len;
  if (len == 0 || len == kJointNameBytes) return false;
  for (size_t i = len; i < kJointNameBytes; ++i) {
    if (out[i]) return false;
  }
  return true;
}

// Checks a whole .osmm version 2 and takes from it what the mod itself needs. Returns what is wrong with it, or null.
const char* readRigFile(const uint8_t* buf, uint32_t n, ModelAsset& out) {
  if (n < 24) return words::kDamaged;
  const uint64_t v = readU32LE(buf + 8), idx = readU32LE(buf + 12);
  const uint32_t joints = readU32LE(buf + 16), clips = readU32LE(buf + 20);
  if (v == 0 || idx < 3 || idx % 3 != 0) return words::kDamaged;
  if (idx / 3 > kMaxRigTriangles) return words::kTooManyTriangles;
  if (joints == 0 || joints > uint32_t(kMaxJoints) || clips > uint32_t(kMaxPlays)) return words::kDamaged;
  const uint64_t indicesAt = 24 + v * 32, bonesAt = indicesAt + idx * 4, weightsAt = bonesAt + v * 4;
  const uint64_t jointsAt = weightsAt + v * 4, namesAt = jointsAt + uint64_t(joints) * kJointRecordBytes;
  if (namesAt > n) return words::kDamaged;
  for (uint64_t i = 0; i < v * 8; ++i) {
    if (!isfinite(readF32LE(buf + 24 + i * 4))) return words::kDamaged;
  }
  for (uint64_t i = 0; i < idx; ++i) {
    if (readU32LE(buf + indicesAt + i * 4) >= v) return words::kDamaged;
  }
  for (uint64_t i = 0; i < v; ++i) {
    uint32_t sum = 0;
    for (int k = 0; k < 4; ++k) {
      if (buf[bonesAt + i * 4 + k] >= joints) return words::kDamaged;
      sum += buf[weightsAt + i * 4 + k];
    }
    if (sum != 255) return words::kDamaged;
  }
  for (uint32_t j = 0; j < joints; ++j) {
    const uint8_t* rec = buf + jointsAt + j * kJointRecordBytes;
    const int parent = static_cast<int16_t>(readU16LE(rec + 32));
    if (!readJointName(rec, out.joints[j]) || parent < -1 || parent >= int(j)) return words::kDamaged;
    for (uint32_t k = 36; k < kJointRecordBytes; k += 4) {
      if (!isfinite(readF32LE(rec + k))) return words::kDamaged;
    }
  }
  uint64_t at = namesAt;
  for (uint32_t c = 0; c < clips; ++c) {
    const uint64_t from = at;
    while (at < n && buf[at]) ++at;
    if (at >= n || at == from) return words::kDamaged;
    copyStr(out.clips[c], sizeof(out.clips[c]), reinterpret_cast<const char*>(buf + from));
    ++at;
  }
  if (at != n) return words::kDamaged;
  out.jointCount = int(joints);
  out.clipCount = int(clips);
  computeMeshAabb(reinterpret_cast<const float*>(buf + 24), uint32_t(v), out.min, out.max);
  return nullptr;
}

// The number of the clip in gClips, or -1 when it can't be played. Each file is tried once.
int findOrLoadClip(const char* pack, const char* name) {
  int slot = -1;
  for (int i = 0; i < kMaxClips; ++i) {
    if (!gClips[i].used) {
      slot = i;
      break;
    }
    if (strcmp(gClips[i].pack, pack) == 0 && strcmp(gClips[i].name, name) == 0) return gClips[i].handle ? i : -1;
  }
  if (slot < 0) {
    logFile(pack, name, words::kTooManyClips);
    return -1;
  }
  ClipAsset& clip = gClips[slot];
  clip = ClipAsset{};
  clip.used = true;
  copyStr(clip.pack, sizeof(clip.pack), pack);
  copyStr(clip.name, sizeof(clip.name), name);
  char file[kClipNameBytes + 8];
  snprintf(file, sizeof(file), "%.*s%s", int(kClipNameBytes - 1), name, words::kClipExt);

  PackUse& use = useOfPack(pack);
  const uint32_t n = isSafePackFileName(file) ? osm_pack_file(pack, file, gFileBuf, kMaxFileBytes) : 0;
  if (n == 0 || n > kMaxFileBytes) {
    logFile(pack, file, words::kMissing);
    return -1;
  }
  if (use.bytes + uint64_t(n) > kMaxPackBytes) {
    logFile(pack, file, words::kPackTooLarge);
    return -1;
  }
  const uint32_t joints = n >= 24 ? readU16LE(gFileBuf + 20) : 0;
  const uint32_t frames = n >= 24 ? readU16LE(gFileBuf + 12) : 0;
  bool good = n >= 24 && memcmp(gFileBuf, "OSMA", 4) == 0 && readU16LE(gFileBuf + 4) == 1 && frames > 0 && joints > 0 &&
              joints <= uint32_t(kMaxJoints);
  if (good && gFileBuf[15] != 1) {
    logFile(pack, file, words::kBodyClip);
    return -1;
  }
  const float fps = good ? readF32LE(gFileBuf + 8) : 0.0f;
  good = good && isfinite(fps) && fps > 0.0f && 24ull + joints * 32ull + uint64_t(frames) * joints * 48ull == n;
  for (uint32_t j = 0; good && j < joints; ++j) good = readJointName(gFileBuf + 24 + j * 32, clip.joints[j]);
  if (good) clip.handle = osm_clip_load(pack, file);
  if (!clip.handle) {
    logFile(pack, file, words::kDamaged);
    return -1;
  }
  clip.jointCount = int(joints);
  clip.frames = frames;
  clip.fps = fps;
  clip.loop = gFileBuf[14] != 0;
  use.bytes += n;
  return slot;
}

bool sharesJoint(const ModelAsset& model, const ClipAsset& clip) {
  for (int j = 0; j < model.jointCount; ++j) {
    for (int k = 0; k < clip.jointCount; ++k) {
      if (strcmp(model.joints[j], clip.joints[k]) == 0) return true;
    }
  }
  return false;
}

// Decodes the node's picture into gRgbaBuf. What is wrong with it goes to the log, and the model stays plain.
bool decodePicture(const ModelAsset& a, uint32_t& w, uint32_t& h, uint32_t& bytes) {
  if (!a.texture[0]) return false;
  const uint32_t n = osm_pack_file(a.pack, a.texture, gPictureBuf, kMaxFileBytes);
  if (n == 0 || n > kMaxFileBytes) {
    logFile(a.pack, a.texture, words::kMissing);
    return false;
  }
  if (!osm_image_decode(gPictureBuf, n, &w, &h, gRgbaBuf, kMaxTextureRgbaBytes) || w == 0 || h == 0 || w > kMaxTextureDim ||
      h > kMaxTextureDim || static_cast<uint64_t>(w) * h * 4ull > kMaxTextureRgbaBytes) {
    logFile(a.pack, a.texture, words::kBadPicture);
    return false;
  }
  bytes = n;
  return true;
}

// Reads the model of a node: a static mesh is made at once, of a rig with bones only the file is read here.
void loadModel(ModelAsset& a) {
  const uint32_t n = osm_pack_file(a.pack, a.mesh, gFileBuf, kMaxFileBytes);
  if (n == 0 || n > kMaxFileBytes) return logFile(a.pack, a.mesh, words::kMissing);
  if (n < 16 || memcmp(gFileBuf, "OSMM", 4) != 0) return logFile(a.pack, a.mesh, words::kDamaged);
  const uint32_t ver = readU32LE(gFileBuf + 4);
  const uint32_t vCount = readU32LE(gFileBuf + 8);
  const uint32_t iCount = readU32LE(gFileBuf + 12);
  if ((ver != 1 && ver != 2) || vCount == 0 || iCount == 0 || (iCount % 3) != 0) return logFile(a.pack, a.mesh, words::kDamaged);
  const uint32_t tris = iCount / 3;
  PackUse& use = useOfPack(a.pack);
  if (use.triangles + uint64_t(tris) > kMaxPackTriangles || use.bytes + uint64_t(n) > kMaxPackBytes) {
    return logFile(a.pack, a.mesh, words::kPackTooLarge);
  }

  if (ver == 2) {
    if (const char* wrong = readRigFile(gFileBuf, n, a)) return logFile(a.pack, a.mesh, wrong);
    a.kind = MODEL_RIG;
    use.triangles += tris;
    use.bytes += n;
    return;
  }

  const uint64_t need = 16ull + static_cast<uint64_t>(vCount) * 32ull + static_cast<uint64_t>(iCount) * 4ull;
  if (need > n) return logFile(a.pack, a.mesh, words::kDamaged);
  const float* pos = reinterpret_cast<const float*>(gFileBuf + 16);
  OsmMeshDesc desc{};
  desc.positions = pos;
  desc.normals = reinterpret_cast<const float*>(gFileBuf + 16 + vCount * 12);
  desc.uvs = reinterpret_cast<const float*>(gFileBuf + 16 + vCount * 24);
  desc.vertex_count = vCount;
  desc.indices = reinterpret_cast<const uint32_t*>(gFileBuf + 16 + vCount * 32);
  desc.index_count = iCount;
  desc.emissive = a.emissive;
  desc.double_sided = a.doubleSided ? 1u : 0u;
  desc.pack_id = a.pack;

  uint32_t tw = 0, th = 0, texBytes = 0;
  if (decodePicture(a, tw, th, texBytes)) {
    desc.texture_rgba = gRgbaBuf;
    desc.texture_w = tw;
    desc.texture_h = th;
  }
  a.staticMesh = osm_mesh_create(&desc);
  if (!a.staticMesh) return logFile(a.pack, a.mesh, words::kRefused);
  a.kind = MODEL_STATIC;
  computeMeshAabb(pos, vCount, a.min, a.max);
  use.triangles += tris;
  use.bytes += n + texBytes;
}

// Hands a rig with bones to the host, which skins it. Its picture is the node's, or the .png named like the model.
void makeArchetype(ModelAsset& a) {
  OsmArchetypeDesc desc{};
  desc.body_scale_hint = 1.0f;
  copyStr(desc.custom_pack_id, sizeof(desc.custom_pack_id), a.pack);
  copyStr(desc.custom_rig_file, sizeof(desc.custom_rig_file), a.mesh);
  if (a.texture[0]) {
    if (!a.pictureChecked) {
      uint32_t w = 0, h = 0, bytes = 0;
      if (decodePicture(a, w, h, bytes)) useOfPack(a.pack).bytes += bytes;
      a.pictureChecked = true;
    }
    copyStr(desc.outfit_pack_id, sizeof(desc.outfit_pack_id), a.pack);
    copyStr(desc.outfit_tex_file, sizeof(desc.outfit_tex_file), a.texture);
  }
  a.made = gNow;
  a.ready = false;
  // The API has 64 bytes for a file's name.
  a.archetype = strlen(a.mesh) < sizeof(desc.custom_rig_file) && strlen(a.texture) < sizeof(desc.outfit_tex_file)
                    ? osm_archetype_from_species(&desc)
                    : 0;
  if (!a.archetype) {
    a.kind = MODEL_FAILED;
    logFile(a.pack, a.mesh, words::kRefused);
  }
}

// The host may throw an archetype out of its cache when others need the room; it is made again after a while.
bool archetypeReady(ModelAsset& a) {
  if (a.kind != MODEL_RIG) return false;
  if (!a.archetype) {
    if (gNow - a.made >= kRemakeSec && gLoadsLeft > 0) {
      --gLoadsLeft;
      makeArchetype(a);
    }
    return false;
  }
  const uint32_t state = osm_archetype_ready(a.archetype);
  a.ready = state == 1;
  if (state > 1) {
    osm_archetype_free(a.archetype);
    a.archetype = 0;
  } else if (!a.ready && !a.slowTold && gNow - a.made > kSlowSec) {
    a.slowTold = true;
    logFile(a.pack, a.mesh, words::kRefused);
  }
  return a.ready;
}

// The number of the node's model in gModels plus 1, 0 when there is no room for another.
int modelSlot(const CachedRig& rig, const RigNode& node) {
  for (int i = 0; i < kMaxModels; ++i) {
    ModelAsset& a = gModels[i];
    if (!a.used) {
      a = ModelAsset{};
      a.used = true;
      a.made = -1e9;
      a.emissive = node.emissive;
      a.doubleSided = node.doubleSided;
      copyStr(a.pack, sizeof(a.pack), rig.pack);
      copyStr(a.mesh, sizeof(a.mesh), node.meshFile);
      copyStr(a.texture, sizeof(a.texture), node.textureFile);
      return i + 1;
    }
    if (strcmp(a.pack, rig.pack) == 0 && strcmp(a.mesh, node.meshFile) == 0 && strcmp(a.texture, node.textureFile) == 0 &&
        a.emissive == node.emissive && a.doubleSided == node.doubleSided) {
      return i + 1;
    }
  }
  logFile(rig.pack, node.meshFile, words::kTooManyModels);
  return 0;
}

ModelAsset* modelOf(const RigNode& node) {
  return node.model > 0 ? &gModels[node.model - 1] : nullptr;
}

// Which clip file each node with bones takes for a play: the nodes whose model names it, or else all that have its bones.
void bindPlay(CachedRig& rig, int p) {
  Play& play = rig.plays[p];
  bool isNamed = false;
  for (int n = 0; n < rig.nodeCount && play.name[0]; ++n) {
    const ModelAsset* a = modelOf(rig.nodes[n]);
    for (int c = 0; a && a->kind == MODEL_RIG && c < a->clipCount; ++c) isNamed = isNamed || strcmp(a->clips[c], play.name) == 0;
  }
  bool isFirst = true;
  for (int n = 0; n < rig.nodeCount; ++n) {
    rig.clipOf[n][p] = -1;
    const ModelAsset* a = modelOf(rig.nodes[n]);
    if (!a || a->kind != MODEL_RIG) continue;
    bool takes = !play.name[0] && a->clipCount > 0;
    for (int c = 0; c < a->clipCount && !takes && isNamed; ++c) takes = strcmp(a->clips[c], play.name) == 0;
    if (!takes && (isNamed || !play.name[0])) continue;
    const int clip = findOrLoadClip(rig.pack, play.name[0] ? play.name : a->clips[0]);
    if (clip < 0 || (!takes && !sharesJoint(*a, gClips[clip]))) continue;
    rig.clipOf[n][p] = static_cast<int16_t>(clip);
    if (isFirst) play.once = play.loop == LOOP_FILE ? !gClips[clip].loop : play.loop == LOOP_OFF;
    isFirst = false;
    const double steps = gClips[clip].loop && !play.once ? gClips[clip].frames : gClips[clip].frames - 1;
    const double seconds = steps / gClips[clip].fps;
    if (seconds > play.seconds) play.seconds = seconds;
  }
  if (isFirst && play.name[0]) logFile(rig.pack, play.name, words::kNothingToMove);
}

// Brings in the files of a rig, those with bones one a draw so that no picture waits for a whole pack. True when all are in.
bool loadRig(CachedRig& rig) {
  while (rig.loaded < rig.nodeCount) {
    RigNode& node = rig.nodes[rig.loaded];
    if (node.meshFile[0]) {
      if (gLoadsLeft <= 0) return false;
      node.model = modelSlot(rig, node);
      ModelAsset* a = modelOf(node);
      if (a && a->kind == MODEL_NEW) {
        a->kind = MODEL_FAILED;
        loadModel(*a);
        if (a->kind == MODEL_RIG) --gLoadsLeft;
      }
      if (a && a->kind == MODEL_RIG) rig.hasBones = true;
    }
    ++rig.loaded;
  }
  if (!rig.hasBones) return true;
  while (rig.bound < rig.playCount) {
    if (gLoadsLeft <= 0) return false;
    --gLoadsLeft;
    bindPlay(rig, rig.bound++);
  }
  return true;
}

int findOrLoadRig(const char* pack, const char* id) {
  if (!isValidRigId(id)) return -1;
  for (int i = 0; i < kMaxCachedRigs; ++i) {
    if (gRigs[i].used && strcmp(gRigs[i].pack, pack) == 0 && strcmp(gRigs[i].id, id) == 0) {
      return gRigs[i].valid ? i : -1;
    }
  }
  int slot = -1;
  for (int i = 0; i < kMaxCachedRigs; ++i) {
    if (!gRigs[i].used) { slot = i; break; }
  }
  if (slot < 0) return -1;

  CachedRig& rig = gRigs[slot];
  rig = CachedRig{};
  rig.used = true;
  copyStr(rig.pack, sizeof(rig.pack), pack);
  copyStr(rig.id, sizeof(rig.id), id);

  static uint8_t jsonBuf[kMaxModelsJsonBytes + 1];
  uint32_t n = osm_pack_file(pack, words::kModelsFile, jsonBuf, kMaxModelsJsonBytes);
  if (n > 0 && n <= kMaxModelsJsonBytes) {
    jsonBuf[n] = '\0';
    parseModelsJsonForRig(reinterpret_cast<const char*>(jsonBuf), n, id, rig);
    if (!rig.valid) logFile(pack, id, words::kNotInPack);
  }
  // Without a list of clips, each model with bones plays the first of its own.
  if (!rig.hasPlays) {
    rig.playCount = 1;
    rig.plays[0].speed = 1.0;
  }
  return rig.valid ? slot : -1;
}

void freeAllRigs() {
  for (ModelAsset& a : gModels) {
    if (a.staticMesh) osm_mesh_free(a.staticMesh);
    if (a.archetype) osm_archetype_free(a.archetype);
  }
  clearFiles();
}

// ---------------------------------------------------------------- Clips and triggers

double phaseOf(const ClipAsset& clip, const Play& play, const TrackSlot& slot) {
  if (slot.isHeld || clip.frames < 2) return 0.0;
  if (play.once) {
    double u = slot.t * clip.fps / (clip.frames - 1);
    if (u > 1.0) u = 1.0;
    // A looping file goes on from its last pose to its first, so the last pose lies before 1.
    return clip.loop ? u * (clip.frames - 1) / clip.frames : u;
  }
  const double turns = slot.t * clip.fps / (clip.loop ? clip.frames : clip.frames - 1);
  return turns - floor(turns);
}

bool advance(const CachedRig& rig, TrackSlot& slot, double dt) {
  if (slot.isHeld) return false;
  const Play& play = rig.plays[slot.play];
  if (play.once && slot.t >= play.seconds) return false;
  slot.t += dt * play.speed;
  if (play.once && slot.t > play.seconds) slot.t = play.seconds;
  return play.seconds > 0.0;
}

// The last clip in the list whose trigger is on plays. With none on, the model stands as the first clip starts. A clip that
// plays once runs back to its start when its own trigger goes off. The app has the same rules in rig-player.ts.
// Returns true while something moves.
bool stepTrack(const CachedRig& rig, Track& tr, double dt, bool rigActive, bool isTriggeredRig, bool hasState,
               const OsmShipState& state, bool anySeated) {
  int want = -1;
  for (int p = 0; p < rig.playCount; ++p) {
    if (rigActive && evalTrigger(rig.plays[p].trigger, hasState, state, anySeated)) want = p;
  }
  const TrackSlot next = want >= 0 ? TrackSlot{want, false, 0.0} : TrackSlot{0, true, 0.0};
  if (!tr.hasBegun) {
    tr.cur = next;
    tr.fade = 1.0;
    // A gear that is out when the ship comes into view doesn't come out once more.
    if (want >= 0 && rig.plays[want].once && (isTriggeredRig || rig.plays[want].trigger != TRIG_ALWAYS)) tr.cur.t = rig.plays[want].seconds;
    tr.hasBegun = hasState;
    return want >= 0;
  }

  bool isOn = tr.cur.isHeld == next.isHeld && tr.cur.play == next.play;
  bool moves = false;
  if (!isOn && tr.fade < 1.0) {
    // A fade is finished before the next begins, or turned round.
    if (tr.old.isHeld == next.isHeld && tr.old.play == next.play) {
      const TrackSlot was = tr.cur;
      tr.cur = tr.old;
      tr.old = was;
      tr.fade = 1.0 - tr.fade;
      isOn = true;
    }
  } else if (!isOn) {
    const Play& play = rig.plays[tr.cur.play];
    if (!tr.cur.isHeld && play.once && want < tr.cur.play && tr.cur.t > 0.0) {
      tr.cur.t -= dt * play.speed;
      if (tr.cur.t < 0.0) tr.cur.t = 0.0;
      return true;
    }
    const bool isSamePose = tr.cur.play == next.play && tr.cur.t <= 0.0;
    tr.old = tr.cur;
    tr.cur = next;
    tr.fade = isSamePose ? 1.0 : 0.0;
  }
  if (advance(rig, tr.cur, dt)) moves = true;
  if (tr.fade < 1.0) {
    advance(rig, tr.old, dt);
    tr.fade += dt / kFadeSec;
    if (tr.fade > 1.0) tr.fade = 1.0;
    moves = true;
  }
  return moves;
}

// One model with bones, where its node stands.
void addActor(const CachedRig& rig, int n, const ModelAsset& a, const Track& tr, const float mat[16]) {
  if (gActorCount >= kMaxActorsPerShip) return;
  OsmActorInstance& actor = gActors[gActorCount++];
  actor = OsmActorInstance{};
  actor.archetype = a.archetype;
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) actor.xform[r * 4 + c] = mat[c * 4 + r];
  }
  const int now = rig.playCount ? rig.clipOf[n][tr.cur.play] : -1;
  const int before = rig.playCount && tr.fade < 1.0 ? rig.clipOf[n][tr.old.play] : -1;
  // Clip 0 is the pose the model rests in.
  if (now >= 0) {
    actor.clip_a = actor.clip_b = gClips[now].handle;
    actor.phase_a = actor.phase_b = static_cast<float>(phaseOf(gClips[now], rig.plays[tr.cur.play], tr.cur));
  }
  if (tr.fade < 1.0) {
    const float w = static_cast<float>(tr.fade * tr.fade * (3.0 - 2.0 * tr.fade));
    if (now < 0 && before >= 0) {
      actor.clip_a = 0;
      actor.phase_a = 0.0f;
      actor.clip_b = gClips[before].handle;
      actor.phase_b = static_cast<float>(phaseOf(gClips[before], rig.plays[tr.old.play], tr.old));
      actor.blend = 1.0f - w;
    } else {
      actor.clip_a = before >= 0 ? gClips[before].handle : 0;
      actor.phase_a = before >= 0 ? static_cast<float>(phaseOf(gClips[before], rig.plays[tr.old.play], tr.old)) : 0.0f;
      actor.blend = w;
    }
  }
  actor.tint_rgba = 0xFFFFFFFFu;
  for (float& l : actor.light) l = -1.0f;
  if (a.doubleSided) actor.flags |= OSM_ACTOR_TWO_SIDED;
  if (a.emissive > 0.0f) {
    actor.flags |= OSM_ACTOR_GLOW;
    for (int c = 0; c < 3; ++c) actor.light[c] = a.emissive;
  }
}

// ---------------------------------------------------------------- Options & state helpers

void readOptions() {
  char buf[32] = {};
  gOpt.animations = true;
  if (osm_option(words::kOptAnimations, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.animations = false;
  gOpt.lights = true;
  if (osm_option(words::kOptLights, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.lights = false;
  gOpt.customModels = true;
  if (osm_option(words::kOptCustomModels, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.customModels = false;
}

ShipTracker* findOrAddShip(OsmShip ship) {
  if (!ship) return nullptr;
  for (int i = 0; i < kMaxShips; ++i) {
    if (gShips[i].ship == ship) {
      gShips[i].lastSeen = gNow;
      return &gShips[i];
    }
  }
  int slot = -1;
  for (int i = 0; i < kMaxShips; ++i) {
    if (!gShips[i].ship) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    // LRU eviction: restore hidden parts and clear lights for the least-recently-seen ship slot.
    slot = 0;
    for (int i = 1; i < kMaxShips; ++i) {
      if (gShips[i].lastSeen < gShips[slot].lastSeen) slot = i;
    }
    for (int p = 0; p < gShips[slot].partCount; ++p) {
      if (gShips[slot].parts[p].used && gShips[slot].parts[p].hidden) {
        osm_part_hide(gShips[slot].ship, gShips[slot].parts[p].partId, 0);
        gShips[slot].parts[p].hidden = false;
      }
    }
    for (uint32_t s = 0; s < uint32_t(kMaxLightsPerShip); ++s) {
      osm_light_clear(gShips[slot].ship, s);
    }
    if (gShips[slot].hasActors) osm_actors_submit(OSM_FRAME_SHIP, gShips[slot].ship, gActors, sizeof(OsmActorInstance), 0);
  }
  gShips[slot] = ShipTracker{};
  gShips[slot].ship = ship;
  gShips[slot].lastSeen = gNow;
  gShips[slot].lastScan = -1e9;
  gShips[slot].lastTick = -1e9;
  return &gShips[slot];
}

void unhideAllForShip(ShipTracker& st) {
  for (int i = 0; i < st.partCount; ++i) {
    if (st.parts[i].used && st.parts[i].hidden) {
      osm_part_hide(st.ship, st.parts[i].partId, 0);
      st.parts[i].hidden = false;
    }
  }
  for (uint32_t slot = 0; slot < kMaxLightsPerShip; ++slot) {
    if (st.activeLightSlots & (1u << slot)) osm_light_clear(st.ship, slot);
  }
  st.activeLightSlots = 0;
  if (st.hasActors) osm_actors_submit(OSM_FRAME_SHIP, st.ship, gActors, sizeof(OsmActorInstance), 0);
  st.hasActors = false;
}

bool evalTrigger(int trig, bool hasState, const OsmShipState& state, bool anySeated) {
  if (!hasState) return false;
  switch (trig) {
  case TRIG_ALWAYS:
    return true;
  case TRIG_PWR:
    return (state.has & OSM_HAS_ON) && (state.on & OSM_POWER_PLANT);
  case TRIG_FTL:
    if (state.size >= sizeof(OsmShipState) && (state.has & OSM_HAS_FTL)) {
      if (state.ftl_state == OSM_FTL_CHARGING || state.ftl_state == OSM_FTL_READY || state.ftl_state == OSM_FTL_ENGAGED) {
        return true;
      }
    }
    return (state.has & OSM_HAS_ON) && (state.on & OSM_FTL);
  case TRIG_ALERT:
    return (state.has & OSM_HAS_ALERT) && state.alert >= OSM_YELLOW;
  case TRIG_GEAR:
    return (state.has & OSM_HAS_ON) && (state.on & (OSM_LANDED | OSM_MOORED));
  case TRIG_SEAT:
    return anySeated;
  case TRIG_DMG:
    return ((state.has & OSM_HAS_WORST_SYSTEM) && state.worst_system < 0.75f) ||
           ((state.has & OSM_HAS_STRUCTURE) && state.structure < 0.75f);
  default:
    return false;
  }
}

float evalLightScale(int behavior, bool hasState, const OsmShipState& state, double now, uint32_t seed) {
  if (behavior == LBEH_ON) return 1.0f;
  if (behavior == LBEH_PULSE) {
    return 0.35f + 0.65f * (0.5f + 0.5f * sinf(static_cast<float>(now * 2.0 * kPi * 1.0 + seed * 0.7)));
  }
  if (behavior == LBEH_FLICKER) {
    float a = sinf(static_cast<float>(now * 19.3 + seed * 1.7));
    float b = sinf(static_cast<float>(now * 43.1 + seed * 3.1));
    float v = 0.72f + 0.28f * (a * 0.6f + b * 0.4f);
    return v < 0.15f ? 0.15f : v;
  }
  if (!hasState) return 0.0f;
  if (behavior == LBEH_ALERT) {
    if (!(state.has & OSM_HAS_ALERT) || state.alert == OSM_GREEN) return 0.0f;
    float rate = (state.alert == OSM_RED) ? 2.5f : 1.0f;
    return 0.3f + 0.7f * (0.5f + 0.5f * sinf(static_cast<float>(now * 2.0 * kPi * rate)));
  }
  if (behavior == LBEH_PWR) return ((state.has & OSM_HAS_ON) && (state.on & OSM_POWER_PLANT)) ? 1.0f : 0.0f;
  if (behavior == LBEH_FTL) return evalTrigger(TRIG_FTL, hasState, state, false) ? 1.0f : 0.0f;
  if (behavior == LBEH_DMG) return evalTrigger(TRIG_DMG, hasState, state, false) ? 1.0f : 0.0f;
  return 1.0f;
}

void emitPartLight(ShipTracker& st, uint32_t& nextSlot, uint32_t& usedMask, const LightSpec& spec,
                   const float mat[16], const float anchor[3], bool hasState, const OsmShipState& state,
                   double now, uint32_t seed) {
  if (!gOpt.lights || !spec.valid || nextSlot >= kMaxLightsPerShip) return;
  float intensity = evalLightScale(spec.behavior, hasState, state, now, seed);
  if (intensity <= 0.005f) return;

  OsmLight lt{};
  matTransformPoint(mat, anchor, lt.at);
  const float baseDir[3] = {0.0f, 1.0f, 0.0f};
  matTransformDir(mat, baseDir, lt.dir);
  for (int c = 0; c < 3; ++c) {
    float v = spec.rgb[c] * intensity * 1.4f;
    if (v > 4.0f) v = 4.0f;
    lt.rgb[c] = v;
  }
  lt.range_ft = spec.rangeFt;
  if (spec.hasCone) {
    float outer = static_cast<float>(spec.coneDeg * kDegToRad);
    float inner = outer * 0.78f;
    lt.cos_inner = cosf(inner);
    lt.cos_outer = cosf(outer);
  } else {
    lt.cos_inner = -1.0f;
    lt.cos_outer = -2.0f;
  }
  lt.aboard_only = 0;

  osm_light_set(st.ship, nextSlot, &lt);
  usedMask |= (1u << nextSlot);
  ++nextSlot;
}

void rescanTaggedParts(ShipTracker& st, double now) {
  st.lastScan = now;
  OsmTaggedPart tagged[kMaxTaggedQuery];
  uint32_t count = osm_parts_tagged(st.ship, words::kTagPrefix, tagged, sizeof(OsmTaggedPart), kMaxTaggedQuery);
  if (count > kMaxTaggedQuery) count = kMaxTaggedQuery;

  static PartEntry next[kMaxAnimatedPerShip];
  int nextCount = 0;

  for (uint32_t i = 0; i < count && nextCount < kMaxAnimatedPerShip; ++i) {
    AnimSpec anim;
    LightSpec light;
    ModelSpec model;
    parseGroupTags(tagged[i].group, anim, light, model);
    if (!anim.valid && !light.valid && !model.valid) continue;

    PartEntry entry{};
    entry.used = true;
    entry.partId = static_cast<uint16_t>(tagged[i].part);
    memcpy(entry.min, tagged[i].min, sizeof(entry.min));
    memcpy(entry.max, tagged[i].max, sizeof(entry.max));
    entry.anim = anim;
    entry.light = light;
    entry.model = model;
    entry.rigSlot = 0;

    // Carry over animation state from previous scan for the same part id.
    for (int k = 0; k < st.partCount; ++k) {
      if (st.parts[k].used && st.parts[k].partId == entry.partId) {
        entry.hidden = st.parts[k].hidden;
        entry.mesh = st.parts[k].mesh;
        entry.weight = st.parts[k].weight;
        entry.phase = st.parts[k].phase;
        memcpy(entry.nodePhase, st.parts[k].nodePhase, sizeof(entry.nodePhase));
        memcpy(entry.nodeWeight, st.parts[k].nodeWeight, sizeof(entry.nodeWeight));
        if (strcmp(entry.model.pack, st.parts[k].model.pack) == 0 && strcmp(entry.model.id, st.parts[k].model.id) == 0) entry.track = st.parts[k].track;
        break;
      }
    }
    if (entry.model.valid && gOpt.customModels) {
      int r = findOrLoadRig(entry.model.pack, entry.model.id);
      entry.rigSlot = (r >= 0) ? (r + 1) : 0;
    }
    next[nextCount++] = entry;
  }

  // Unhide parts that are no longer tagged.
  for (int k = 0; k < st.partCount; ++k) {
    if (!st.parts[k].used || !st.parts[k].hidden) continue;
    bool stillPresent = false;
    for (int j = 0; j < nextCount; ++j) {
      if (next[j].partId == st.parts[k].partId) {
        stillPresent = true;
        break;
      }
    }
    if (!stillPresent) osm_part_hide(st.ship, st.parts[k].partId, 0);
  }

  for (int j = 0; j < nextCount; ++j) st.parts[j] = next[j];
  for (int j = nextCount; j < kMaxAnimatedPerShip; ++j) st.parts[j] = PartEntry{};
  st.partCount = nextCount;
}

} // namespace

OSM_NO_DISPLAYS
OSM_NO_EVENTS

int osm_mod_start(void) {
  readOptions();
  gLastOptionPoll = 0.0;
  for (int i = 0; i < kMaxShips; ++i) gShips[i] = ShipTracker{};
  clearFiles();
  osm_log(words::kStarted);
  return 1;
}

void osm_mod_stop(void) {
  for (int i = 0; i < kMaxShips; ++i) {
    if (gShips[i].ship) unhideAllForShip(gShips[i]);
    gShips[i] = ShipTracker{};
  }
  freeAllRigs();
  osm_log(words::kStopped);
}

void osm_ship_draw(OsmShip ship, double seconds) {
  if (!ship) return;
  gNow = seconds;
  if (seconds - gLastOptionPoll >= kOptionPollSec) {
    gLastOptionPoll = seconds;
    readOptions();
  }

  ShipTracker* st = findOrAddShip(ship);
  if (!st) return;

  double dt = (st->lastTick < -1e8) ? (1.0 / 60.0) : (seconds - st->lastTick);
  if (dt < 0.0) dt = 0.0;
  if (dt > 0.25) dt = 0.25;
  st->lastTick = seconds;

  if (!st->seen || seconds - st->lastScan >= kScanIntervalSec) {
    st->seen = true;
    rescanTaggedParts(*st, seconds);
  }

  OsmShipState state{};
  bool hasState = osm_ship_state(ship, &state) != 0;

  bool anySeated = false;
  if (hasState) {
    OsmStation stations[kMaxStationsQuery];
    uint32_t sc = osm_stations(ship, stations, sizeof(OsmStation), kMaxStationsQuery);
    if (sc > kMaxStationsQuery) sc = kMaxStationsQuery;
    for (uint32_t i = 0; i < sc; ++i) {
      if (stations[i].who != OSM_NOBODY) {
        anySeated = true;
        break;
      }
    }
  }

  uint32_t nextLightSlot = 0;
  uint32_t usedLightMask = 0;
  bool needHighPace = false;
  bool needMedPace = false;
  gActorCount = 0;
  gLoadsLeft = 1;

  for (int i = 0; i < st->partCount; ++i) {
    PartEntry& pe = st->parts[i];
    if (!pe.used) continue;

    float partCenter[3] = {
        (pe.min[0] + pe.max[0]) * 0.5f,
        (pe.min[1] + pe.max[1]) * 0.5f,
        (pe.min[2] + pe.max[2]) * 0.5f,
    };

    float partMat[16];
    matIdentity(partMat);

    // 1. #osm1-anim-... on stock part mesh (hull / Part_Mesh)
    if (pe.anim.valid && gOpt.animations) {
      if (!pe.hidden) {
        osm_part_hide(ship, pe.partId, 1);
        pe.hidden = true;
      }
      if (!pe.mesh) pe.mesh = osm_part_mesh_of(ship, pe.partId);

      bool active = evalTrigger(pe.anim.trigger, hasState, state, anySeated);
      if (stepAnim(pe.anim, active, dt, pe.weight, pe.phase)) needHighPace = true;

      float pivot[3];
      computePivot(pe.min, pe.max, pe.anim.motion, pe.anim.axis, pe.anim.pivot, pivot);
      buildAnimMatrix(pe.anim, pivot, pe.weight, pe.phase, partMat);

      if (pe.mesh) osm_draw_mesh(ship, pe.mesh, partMat, 0xFFFFFFFFu, 0.0f);
    } else if (pe.hidden && !(pe.model.valid && gOpt.customModels && pe.rigSlot > 0)) {
      osm_part_hide(ship, pe.partId, 0);
      pe.hidden = false;
      pe.weight = 0.0f;
      pe.phase = 0.0;
    }

    // 2. #osm1-light-... transformed by the SAME 4x4 matrix when paired with #osm1-anim-...
    if (pe.light.valid && gOpt.lights) {
      if (pe.light.behavior == LBEH_PULSE || pe.light.behavior == LBEH_FLICKER || pe.light.behavior == LBEH_ALERT) {
        needMedPace = true;
      }
      emitPartLight(*st, nextLightSlot, usedLightMask, pe.light, partMat, partCenter, hasState, state, seconds, pe.partId);
    }

    // 3. #osm1-model-<pack>-<id> custom rig
    if (pe.model.valid && gOpt.customModels && pe.rigSlot > 0 && pe.rigSlot <= kMaxCachedRigs) {
      CachedRig& rig = gRigs[pe.rigSlot - 1];
      const bool isLoaded = loadRig(rig);
      if (!isLoaded) needHighPace = true;
      bool rigActive = evalTrigger(pe.model.trigger, hasState, state, anySeated);
      if (isLoaded && rig.hasBones &&
          stepTrack(rig, pe.track, dt, rigActive, pe.model.trigger != TRIG_ALWAYS, hasState, state, anySeated)) {
        needHighPace = true;
      }
      // The part itself stays on show until there is something to put in its place.
      bool isDrawn = true;
      for (int n = 0; n < rig.nodeCount; ++n) isDrawn = isDrawn && !rig.nodes[n].meshFile[0];

      float worldMats[kMaxRigNodes][16];
      for (int n = 0; n < rig.nodeCount; ++n) {
        RigNode& node = rig.nodes[n];
        float localBase[16];
        matTranslate(localBase, node.offset[0], node.offset[1], node.offset[2]);

        ModelAsset* model = modelOf(node);

        float localAnim[16];
        matIdentity(localAnim);
        if (node.anim.valid) {
          bool nodeAct = rigActive && evalTrigger(node.anim.trigger, hasState, state, anySeated);
          if (stepAnim(node.anim, nodeAct, dt, pe.nodeWeight[n], pe.nodePhase[n])) needHighPace = true;
          float nodePivot[3] = {0.0f, 0.0f, 0.0f};
          if (model) {
            computePivot(model->min, model->max, node.anim.motion, node.anim.axis, node.pivot, nodePivot);
          }
          buildAnimMatrix(node.anim, nodePivot, pe.nodeWeight[n], pe.nodePhase[n], localAnim);
        }

        float localMat[16];
        matMul(localBase, localAnim, localMat);

        if (node.parentSlot > 0 && node.parentSlot <= n) {
          matMul(worldMats[node.parentSlot - 1], localMat, worldMats[n]);
        } else {
          float rootT[16];
          matTranslate(rootT, partCenter[0], partCenter[1], partCenter[2]);
          matMul(rootT, localMat, worldMats[n]);
        }

        if (model && model->kind == MODEL_STATIC) {
          osm_draw_mesh(ship, model->staticMesh, worldMats[n], 0xFFFFFFFFu, node.emissive);
          isDrawn = true;
        } else if (model && isLoaded && model->kind == MODEL_RIG) {
          if (archetypeReady(*model)) {
            addActor(rig, n, *model, pe.track, worldMats[n]);
            isDrawn = true;
          } else if (!model->slowTold) {
            needHighPace = true;
          }
        }

        if (node.light.valid) {
          const float origin[3] = {0.0f, 0.0f, 0.0f};
          emitPartLight(*st, nextLightSlot, usedLightMask, node.light, worldMats[n], origin, hasState, state, seconds,
                        static_cast<uint32_t>(pe.partId * 64 + n));
        }
      }
      if (isDrawn && !pe.hidden) {
        osm_part_hide(ship, pe.partId, 1);
        pe.hidden = true;
      }
    }
  }

  if (gActorCount > 0 || st->hasActors) {
    osm_actors_submit(OSM_FRAME_SHIP, ship, gActors, sizeof(OsmActorInstance), static_cast<uint32_t>(gActorCount));
    st->hasActors = gActorCount > 0;
  }

  // Clear light slots that were active last frame but are no longer used.
  uint32_t stale = st->activeLightSlots & ~usedLightMask;
  for (uint32_t slot = 0; slot < kMaxLightsPerShip; ++slot) {
    if (stale & (1u << slot)) osm_light_clear(ship, slot);
  }
  st->activeLightSlots = usedLightMask;

  uint32_t wantPace = needHighPace ? 60u : (needMedPace ? 30u : 10u);
  if (wantPace != st->lastPace) {
    st->lastPace = wantPace;
    osm_ship_pace(ship, wantPace);
  }
}
