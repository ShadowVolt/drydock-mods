// SPDX-License-Identifier: MIT
// Animated 3D ship parts, custom model rigs, and part-anchored dynamic lights (API 1.1).
// Parses #osm1-anim-..., #osm1-light-..., and #osm1-model-<pack>-<id> tags independently,
// hides stock parts via osm_part_hide, transforms meshes around pivot (c/lo/hi) with smooth
// easing at 60 Hz active / 10 Hz resting, transforms linked lights by the same 4x4 matrix,
// and parses "models" packs' models.json rigs within hard budgets.
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

#include "words.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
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
constexpr uint32_t kMaxModelsJsonBytes = 131072;
constexpr uint32_t kMaxPackBytes = 16u * 1024u * 1024u;
constexpr uint32_t kMaxPackTriangles = 100000u;
constexpr uint32_t kMaxTextureDim = 1024u;
constexpr uint32_t kMaxTextureRgbaBytes = 4u * 1024u * 1024u;
constexpr uint32_t kMaxTextureFileBytes = 4u * 1024u * 1024u;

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
  OsmMesh mesh = 0;
  bool meshAttempted = false;
  bool hasBounds = false;
  float min[3] = {0.0f, 0.0f, 0.0f};
  float max[3] = {0.0f, 0.0f, 0.0f};
};

struct CachedRig {
  bool used = false;
  bool valid = false;
  char pack[48] = {};
  char id[40] = {};
  int nodeCount = 0;
  RigNode nodes[kMaxRigNodes];
  uint32_t packTrisUsed = 0;
  uint32_t packBytesUsed = 0;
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
};

struct ShipTracker {
  OsmShip ship = 0;
  bool seen = false;
  double lastSeen = -1e9;
  double lastScan = 0.0;
  double lastTick = 0.0;
  uint32_t lastPace = 0;
  int partCount = 0;
  PartEntry parts[kMaxAnimatedPerShip];
  uint32_t activeLightSlots = 0;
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
        RigNode tempNodes[kMaxRigNodes];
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

// Loads a simple packed OSMM v1 mesh file (and optional PNG texture) from a "models" pack if present and within budget.
OsmMesh tryLoadRigMesh(CachedRig& rig, RigNode& node) {
  if (node.meshAttempted) return node.mesh;
  node.meshAttempted = true;
  if (!node.meshFile[0]) return 0;

  constexpr uint32_t kMaxMeshRead = 2u * 1024u * 1024u;
  static uint8_t buf[kMaxMeshRead];
  static uint8_t texBuf[kMaxTextureFileBytes];
  static uint8_t rgbaBuf[kMaxTextureRgbaBytes];
  uint32_t n = osm_pack_file(rig.pack, node.meshFile, buf, kMaxMeshRead);
  if (n < 16 || n > kMaxMeshRead || memcmp(buf, "OSMM", 4) != 0) return 0;
  if (rig.packBytesUsed + n > kMaxPackBytes) return 0;

  uint32_t ver = readU32LE(buf + 4);
  uint32_t vCount = readU32LE(buf + 8);
  uint32_t iCount = readU32LE(buf + 12);
  if (ver != 1 || vCount == 0 || iCount == 0 || (iCount % 3) != 0) return 0;
  uint32_t tris = iCount / 3;
  if (rig.packTrisUsed + tris > kMaxPackTriangles) return 0;

  uint64_t need = 16ull + static_cast<uint64_t>(vCount) * 32ull + static_cast<uint64_t>(iCount) * 4ull;
  if (need > n) return 0;

  const float* pos = reinterpret_cast<const float*>(buf + 16);
  const float* nrm = reinterpret_cast<const float*>(buf + 16 + vCount * 12);
  const float* uv = reinterpret_cast<const float*>(buf + 16 + vCount * 24);
  const uint32_t* idx = reinterpret_cast<const uint32_t*>(buf + 16 + vCount * 32);

  OsmMeshDesc desc{};
  desc.positions = pos;
  desc.normals = nrm;
  desc.uvs = uv;
  desc.vertex_count = vCount;
  desc.indices = idx;
  desc.index_count = iCount;
  desc.emissive = node.emissive;
  desc.double_sided = node.doubleSided ? 1u : 0u;
  desc.pack_id = rig.pack;

  uint32_t texBytes = 0;
  if (node.textureFile[0]) {
    uint32_t tn = osm_pack_file(rig.pack, node.textureFile, texBuf, kMaxTextureFileBytes);
    if (tn > 0 && tn <= kMaxTextureFileBytes &&
        static_cast<uint64_t>(rig.packBytesUsed) + n + tn <= kMaxPackBytes) {
      uint32_t tw = 0;
      uint32_t th = 0;
      if (osm_image_decode(texBuf, tn, &tw, &th, rgbaBuf, kMaxTextureRgbaBytes) &&
          tw > 0 && th > 0 && tw <= kMaxTextureDim && th <= kMaxTextureDim &&
          static_cast<uint64_t>(tw) * static_cast<uint64_t>(th) * 4ull <= kMaxTextureRgbaBytes) {
        desc.texture_rgba = rgbaBuf;
        desc.texture_w = tw;
        desc.texture_h = th;
        texBytes = tn;
      }
    }
  }

  OsmMesh m = osm_mesh_create(&desc);
  if (m) {
    node.mesh = m;
    computeMeshAabb(pos, vCount, node.min, node.max);
    node.hasBounds = true;
    rig.packTrisUsed += tris;
    rig.packBytesUsed += n + texBytes;
  }
  return m;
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
  }
  return rig.valid ? slot : -1;
}

void freeAllRigs() {
  for (int i = 0; i < kMaxCachedRigs; ++i) {
    if (!gRigs[i].used) continue;
    for (int n = 0; n < gRigs[i].nodeCount; ++n) {
      if (gRigs[i].nodes[n].mesh) {
        osm_mesh_free(gRigs[i].nodes[n].mesh);
        gRigs[i].nodes[n].mesh = 0;
      }
    }
    gRigs[i] = CachedRig{};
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

  PartEntry next[kMaxAnimatedPerShip];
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
  for (int i = 0; i < kMaxCachedRigs; ++i) gRigs[i] = CachedRig{};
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
    } else if (pe.hidden && !pe.model.valid) {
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
      if (!pe.hidden) {
        osm_part_hide(ship, pe.partId, 1);
        pe.hidden = true;
      }
      bool rigActive = evalTrigger(pe.model.trigger, hasState, state, anySeated);

      float worldMats[kMaxRigNodes][16];
      for (int n = 0; n < rig.nodeCount; ++n) {
        RigNode& node = rig.nodes[n];
        float localBase[16];
        matTranslate(localBase, node.offset[0], node.offset[1], node.offset[2]);

        // Load mesh first so its AABB bounds are available for per-node pivot calculation.
        OsmMesh m = tryLoadRigMesh(rig, node);

        float localAnim[16];
        matIdentity(localAnim);
        if (node.anim.valid) {
          bool nodeAct = rigActive && evalTrigger(node.anim.trigger, hasState, state, anySeated);
          if (stepAnim(node.anim, nodeAct, dt, pe.nodeWeight[n], pe.nodePhase[n])) needHighPace = true;
          float nodePivot[3] = {0.0f, 0.0f, 0.0f};
          if (node.hasBounds) {
            computePivot(node.min, node.max, node.anim.motion, node.anim.axis, node.pivot, nodePivot);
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

        if (m) osm_draw_mesh(ship, m, worldMats[n], 0xFFFFFFFFu, node.emissive);

        if (node.light.valid) {
          const float origin[3] = {0.0f, 0.0f, 0.0f};
          emitPartLight(*st, nextLightSlot, usedLightMask, node.light, worldMats[n], origin, hasState, state, seconds,
                        static_cast<uint32_t>(pe.partId * 64 + n));
        }
      }
    }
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
