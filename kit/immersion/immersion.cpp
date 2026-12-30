// SPDX-License-Identifier: MIT
// Ship-level combat immersion effects (API 1.1).
// Drives hit-severity interior light dips and brownout flickers, configurable alert
// lighting tint, cosmetic console explosions on system thresholds and heavy hits
// (with per-station cooldowns), and persistent plasma fires/embers/lights/crackle
// loops on damaged placed systems (stopping cleanly when repaired or left).
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

#include "words.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr int kMaxShips = 8;
constexpr int kMaxSystems = 128;
constexpr int kMaxStations = 64;
constexpr int kMaxFlashes = 4;     // light slots 0..3 (aboard_only = 0)
constexpr int kMaxFires = 6;       // light slots 4..9 (aboard_only = 1, interior systems)
constexpr int kMaxHullFires = 6;   // light slots 10..15 (aboard_only = 0, exterior hull)
constexpr int kMaxHullAnchors = 32;
constexpr int kMaxCooldowns = 24;
constexpr uint32_t kFireLightBase = 4;
constexpr uint32_t kHullFireLightBase = 10;

constexpr double kScaleRefreshSec = 0.25; // strictly below 1.0 s auto-reset
constexpr double kOptionPollSec = 1.0;
constexpr double kStationCooldownSec = 3.5;
constexpr double kFlashDurationSec = 0.45;
constexpr float kFireThreshold = 0.5f;
constexpr float kHullFireThreshold = 0.75f;
constexpr float kHeavyHitSeverity = 0.45f;

enum AlertTintMode { TINT_OFF = 0, TINT_SUBTLE = 1, TINT_STRONG = 2 };

struct Options {
  bool flickers = true;
  int alertTint = TINT_SUBTLE;
  bool explosions = true;
  bool plasmaFires = true;
  bool hullEffects = true;
  float sfxVol = 0.75f;
};

struct HullAnchor {
  float at[3] = {};
  float normal[3] = {0.0f, 0.0f, 1.0f};
};

struct HullFire {
  bool active = false;
  bool fromHit = false;
  float at[3] = {};
  float normal[3] = {0.0f, 0.0f, 1.0f};
  double startedAt = -1e9;
  double lastEmit = -1e9;
};

struct ExplosionFlash {
  bool active = false;
  float at[3] = {};
  double startAt = 0.0;
};

struct PlasmaFire {
  bool active = false;
  uint32_t systemKind = 0;
  uint32_t partId = 0;
  float at[3] = {};
  float left = 1.0f;
  uint32_t voice = 0;
  double lastEmit = -1e9;
};

struct StationCooldown {
  bool used = false;
  uint32_t key = 0;
  double lastAt = -1e9;
};

struct ShipFx {
  OsmShip ship = 0;
  double lastSeen = -1e9;
  uint32_t alert = OSM_GREEN;
  double dipStart = -1e9;
  double dipDur = 0.0;
  float dipStrength = 0.0f;
  double lastScaleSent = -1e9;
  bool scaleActive = false;
  bool hullScanned = false;
  int hullAnchorCount = 0;
  uint32_t lastPace = 0;
  uint32_t rng = 0x13579BDFu;
  HullAnchor hullAnchors[kMaxHullAnchors];
  ExplosionFlash flashes[kMaxFlashes];
  PlasmaFire fires[kMaxFires];
  HullFire hullFires[kMaxHullFires];
  StationCooldown cooldowns[kMaxCooldowns];
};

Options gOpt;
double gNow = 0.0;
double gLastOptionPoll = -1e9;
OsmSound gExplosionSound = 0;
OsmSound gCrackleSound = 0;
ShipFx gShips[kMaxShips];

float clampf(float v, float lo, float hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

uint32_t nextRng(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}

float rand01(uint32_t& s) {
  return static_cast<float>(nextRng(s) & 0xFFFFFFu) / 16777216.0f;
}

float randSigned(uint32_t& s) {
  return rand01(s) * 2.0f - 1.0f;
}

float parsePercentOption(const char* id, float fallback) {
  char buf[32] = {};
  if (!osm_option(id, buf, sizeof(buf)) || !buf[0]) return fallback;
  char* end = nullptr;
  long v = strtol(buf, &end, 10);
  if (end == buf) return fallback;
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  return static_cast<float>(v) * 0.01f;
}

void readOptions() {
  char buf[32] = {};
  gOpt.flickers = true;
  if (osm_option(words::kOptFlickers, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.flickers = false;

  gOpt.alertTint = TINT_SUBTLE;
  if (osm_option(words::kOptAlertTint, buf, sizeof(buf))) {
    if (strcmp(buf, "off") == 0) gOpt.alertTint = TINT_OFF;
    else if (strcmp(buf, "subtle") == 0) gOpt.alertTint = TINT_SUBTLE;
    else if (strcmp(buf, "strong") == 0) gOpt.alertTint = TINT_STRONG;
  }

  gOpt.explosions = true;
  if (osm_option(words::kOptExplosions, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.explosions = false;

  gOpt.plasmaFires = true;
  if (osm_option(words::kOptPlasmaFires, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.plasmaFires = false;

  gOpt.hullEffects = true;
  if (osm_option(words::kOptHullEffects, buf, sizeof(buf)) && strcmp(buf, "off") == 0) gOpt.hullEffects = false;

  gOpt.sfxVol = parsePercentOption(words::kOptSfxVolume, 0.75f);
}

void loadSounds() {
  gExplosionSound = osm_sound_load("", words::kExplosionClip, OSM_AUDIO_SFX);
  if (!gExplosionSound) gExplosionSound = osm_sound_load(words::kPrimaryPack, words::kExplosionClip, OSM_AUDIO_SFX);
  if (!gExplosionSound) gExplosionSound = osm_sound_load(words::kFallbackPack, words::kExplosionClip, OSM_AUDIO_SFX);
  if (!gExplosionSound) gExplosionSound = osm_sound_load("", words::kExplosionFallback, OSM_AUDIO_SFX);
  if (!gExplosionSound) gExplosionSound = osm_sound_load(words::kPrimaryPack, words::kExplosionFallback, OSM_AUDIO_SFX);
  if (!gExplosionSound) gExplosionSound = osm_sound_load(words::kFallbackPack, words::kExplosionFallback, OSM_AUDIO_SFX);

  gCrackleSound = osm_sound_load("", words::kCrackleClip, OSM_AUDIO_SFX);
  if (!gCrackleSound) gCrackleSound = osm_sound_load(words::kPrimaryPack, words::kCrackleClip, OSM_AUDIO_SFX);
  if (!gCrackleSound) gCrackleSound = osm_sound_load(words::kFallbackPack, words::kCrackleClip, OSM_AUDIO_SFX);
  if (!gCrackleSound) gCrackleSound = osm_sound_load("", words::kCrackleFallback, OSM_AUDIO_SFX);
  if (!gCrackleSound) gCrackleSound = osm_sound_load(words::kPrimaryPack, words::kCrackleFallback, OSM_AUDIO_SFX);
  if (!gCrackleSound) gCrackleSound = osm_sound_load(words::kFallbackPack, words::kCrackleFallback, OSM_AUDIO_SFX);
}

void freeSounds() {
  if (gExplosionSound) {
    osm_sound_free(gExplosionSound);
    gExplosionSound = 0;
  }
  if (gCrackleSound) {
    osm_sound_free(gCrackleSound);
    gCrackleSound = 0;
  }
}

void clearShipFx(ShipFx& fx) {
  if (!fx.ship) return;
  for (int i = 0; i < kMaxFlashes; ++i) {
    if (fx.flashes[i].active) osm_light_clear(fx.ship, static_cast<uint32_t>(i));
    fx.flashes[i].active = false;
  }
  for (int i = 0; i < kMaxFires; ++i) {
    if (fx.fires[i].active) {
      if (fx.fires[i].voice) osm_sound_stop(fx.fires[i].voice);
      osm_light_clear(fx.ship, kFireLightBase + static_cast<uint32_t>(i));
    }
    fx.fires[i] = PlasmaFire{};
  }
  for (int i = 0; i < kMaxHullFires; ++i) {
    if (fx.hullFires[i].active) osm_light_clear(fx.ship, kHullFireLightBase + static_cast<uint32_t>(i));
    fx.hullFires[i] = HullFire{};
  }
  osm_room_light_scale(fx.ship, "", 1.0f, 1.0f, 1.0f);
  fx = ShipFx{};
}

ShipFx* findOrAddShip(OsmShip ship) {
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
    // LRU eviction: release the least-recently-seen ship's lights/voices/scale before reusing its slot.
    slot = 0;
    for (int i = 1; i < kMaxShips; ++i) {
      if (gShips[i].lastSeen < gShips[slot].lastSeen) slot = i;
    }
    clearShipFx(gShips[slot]);
  }
  gShips[slot] = ShipFx{};
  gShips[slot].ship = ship;
  gShips[slot].lastSeen = gNow;
  gShips[slot].dipStart = -1e9;
  gShips[slot].lastScaleSent = -1e9;
  gShips[slot].rng = 0x2468ACE1u ^ (ship * 2654435761u);
  for (int f = 0; f < kMaxFires; ++f) gShips[slot].fires[f].lastEmit = -1e9;
  for (int f = 0; f < kMaxHullFires; ++f) {
    gShips[slot].hullFires[f].lastEmit = -1e9;
    gShips[slot].hullFires[f].startedAt = -1e9;
  }
  for (int c = 0; c < kMaxCooldowns; ++c) gShips[slot].cooldowns[c].lastAt = -1e9;
  return &gShips[slot];
}

bool checkAndStampCooldown(ShipFx& fx, uint32_t key, double now) {
  int empty = -1;
  int oldestIdx = 0;
  double oldestAt = 1e30;
  for (int i = 0; i < kMaxCooldowns; ++i) {
    if (fx.cooldowns[i].used && fx.cooldowns[i].key == key) {
      if (now - fx.cooldowns[i].lastAt < kStationCooldownSec) return false;
      fx.cooldowns[i].lastAt = now;
      return true;
    }
    if (!fx.cooldowns[i].used && empty < 0) empty = i;
    if (fx.cooldowns[i].lastAt < oldestAt) {
      oldestAt = fx.cooldowns[i].lastAt;
      oldestIdx = i;
    }
  }
  int slot = (empty >= 0) ? empty : oldestIdx;
  fx.cooldowns[slot].used = true;
  fx.cooldowns[slot].key = key;
  fx.cooldowns[slot].lastAt = now;
  return true;
}

bool findExplosionPos(OsmShip ship, const OsmEvent& ev, float outAt[3], uint32_t& outKey) {
  OsmSystem systems[kMaxSystems];
  uint32_t sysCount = osm_systems(ship, systems, sizeof(OsmSystem), kMaxSystems);
  if (sysCount > kMaxSystems) sysCount = kMaxSystems;

  // 1. Exact matching placed system.
  for (uint32_t i = 0; i < sysCount; ++i) {
    if (systems[i].placed && systems[i].kind == ev.system && systems[i].part == ev.part) {
      memcpy(outAt, systems[i].at, sizeof(float) * 3);
      outKey = (ev.system << 16) ^ ev.part;
      return true;
    }
  }
  // 2. Impact position when provided by API 1.1 OSM_EVENT_HIT.
  if (ev.size >= sizeof(OsmEvent) && (ev.flags & OSM_HIT_HAS_AT)) {
    memcpy(outAt, ev.at, sizeof(float) * 3);
    outKey = 0x80000000u ^ static_cast<uint32_t>(ev.at[0] * 10.0f) ^ (static_cast<uint32_t>(ev.at[1] * 10.0f) << 12);
    return true;
  }
  // 3. Pick a placed station (preferring occupied ones, deterministic fallback).
  OsmStation stations[kMaxStations];
  uint32_t stCount = osm_stations(ship, stations, sizeof(OsmStation), kMaxStations);
  if (stCount > kMaxStations) stCount = kMaxStations;
  if (stCount > 0) {
    uint32_t pick = (ev.system * 7u + ev.part * 13u) % stCount;
    for (uint32_t i = 0; i < stCount; ++i) {
      uint32_t idx = (pick + i) % stCount;
      if (stations[idx].who != OSM_NOBODY) {
        memcpy(outAt, stations[idx].at, sizeof(float) * 3);
        outKey = 0x40000000u ^ stations[idx].part;
        return true;
      }
    }
    memcpy(outAt, stations[pick].at, sizeof(float) * 3);
    outKey = 0x40000000u ^ stations[pick].part;
    return true;
  }
  return false;
}

void triggerConsoleExplosion(ShipFx& fx, const OsmEvent& ev, double now) {
  if (!gOpt.explosions) return;
  float at[3] = {};
  uint32_t key = 0;
  if (!findExplosionPos(fx.ship, ev, at, key)) return;
  if (!checkAndStampCooldown(fx, key, now)) return;

  constexpr int kSparks = 18;
  constexpr int kFlashes = 2;
  constexpr int kSmoke = 8;
  OsmParticle list[kSparks + kFlashes + kSmoke];
  int idx = 0;

  for (int i = 0; i < kSparks; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + randSigned(fx.rng) * 0.4f;
    p.at[1] = at[1] + randSigned(fx.rng) * 0.4f;
    p.at[2] = at[2] + rand01(fx.rng) * 0.5f;
    p.vel[0] = randSigned(fx.rng) * (4.0f + rand01(fx.rng) * 6.0f);
    p.vel[1] = randSigned(fx.rng) * (4.0f + rand01(fx.rng) * 6.0f);
    p.vel[2] = 2.0f + rand01(fx.rng) * 6.5f;
    p.size_start = 0.28f;
    p.size_end = 0.04f;
    p.rgba_start = OSM_RGBA(255, 224, 128, 255);
    p.rgba_end = OSM_RGBA(255, 96, 16, 0);
    p.lifetime = 0.45f + rand01(fx.rng) * 0.55f;
    p.drag = 1.6f;
    p.gravity = 14.0f;
    p.style = OSM_PARTICLE_SPARK;
    list[idx++] = p;
  }
  for (int i = 0; i < kFlashes; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + randSigned(fx.rng) * 0.2f;
    p.at[1] = at[1] + randSigned(fx.rng) * 0.2f;
    p.at[2] = at[2] + 0.35f;
    p.size_start = 1.2f;
    p.size_end = 3.6f;
    p.rgba_start = OSM_RGBA(255, 248, 210, 235);
    p.rgba_end = OSM_RGBA(255, 130, 32, 0);
    p.lifetime = 0.22f + rand01(fx.rng) * 0.1f;
    p.drag = 0.5f;
    p.gravity = 0.0f;
    p.style = OSM_PARTICLE_FLASH;
    list[idx++] = p;
  }
  for (int i = 0; i < kSmoke; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + randSigned(fx.rng) * 0.6f;
    p.at[1] = at[1] + randSigned(fx.rng) * 0.6f;
    p.at[2] = at[2] + 0.4f + rand01(fx.rng) * 0.5f;
    p.vel[0] = randSigned(fx.rng) * 1.1f;
    p.vel[1] = randSigned(fx.rng) * 1.1f;
    p.vel[2] = 1.2f + rand01(fx.rng) * 1.8f;
    p.size_start = 0.8f;
    p.size_end = 2.9f;
    p.rgba_start = OSM_RGBA(92, 86, 80, 175);
    p.rgba_end = OSM_RGBA(48, 46, 44, 0);
    p.lifetime = 1.4f + rand01(fx.rng) * 1.2f;
    p.drag = 0.8f;
    p.gravity = -0.6f;
    p.style = OSM_PARTICLE_SMOKE;
    list[idx++] = p;
  }
  osm_particles_emit(fx.ship, list, static_cast<uint32_t>(idx));

  // Allocate warm point light flash slot (0..3).
  int slot = 0;
  double oldest = 1e30;
  for (int i = 0; i < kMaxFlashes; ++i) {
    if (!fx.flashes[i].active) { slot = i; break; }
    if (fx.flashes[i].startAt < oldest) { oldest = fx.flashes[i].startAt; slot = i; }
  }
  fx.flashes[slot].active = true;
  memcpy(fx.flashes[slot].at, at, sizeof(float) * 3);
  fx.flashes[slot].startAt = now;

  if (gExplosionSound && gOpt.sfxVol > 0.001f) {
    float pitch = 0.92f + rand01(fx.rng) * 0.16f;
    osm_sound_play(gExplosionSound, fx.ship, at, gOpt.sfxVol, pitch, 0);
  }
}

void normalizeVec3(const float in[3], float out[3], const float fallback[3]) {
  float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
  if (len > 1e-4f) {
    out[0] = in[0] / len;
    out[1] = in[1] / len;
    out[2] = in[2] / len;
  } else {
    out[0] = fallback[0];
    out[1] = fallback[1];
    out[2] = fallback[2];
  }
}

void ensureHullAnchors(ShipFx& fx) {
  if (fx.hullScanned || !fx.ship) return;
  float probe[9] = {};
  uint32_t total = osm_ship_triangles(fx.ship, 0, probe, 1);
  if (total == 0) return; // Hull triangles may arrive after first draw.
  fx.hullScanned = true;

  const float upFallback[3] = {0.0f, 0.0f, 1.0f};
  // Stride-sample across the full hull triangle count so anchors span the entire exterior hull.
  uint32_t samples = total < static_cast<uint32_t>(kMaxHullAnchors) ? total : static_cast<uint32_t>(kMaxHullAnchors);
  int count = 0;
  for (uint32_t k = 0; k < samples; ++k) {
    uint32_t idx = (k * total) / samples;
    float p[9] = {};
    if (osm_ship_triangles(fx.ship, idx, p, 1) == 0) continue;
    float e1[3] = {p[3] - p[0], p[4] - p[1], p[5] - p[2]};
    float e2[3] = {p[6] - p[0], p[7] - p[1], p[8] - p[2]};
    float n[3] = {
        e1[1] * e2[2] - e1[2] * e2[1],
        e1[2] * e2[0] - e1[0] * e2[2],
        e1[0] * e2[1] - e1[1] * e2[0],
    };
    float area2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (area2 < 1e-4f) continue;
    HullAnchor& a = fx.hullAnchors[count++];
    a.at[0] = (p[0] + p[3] + p[6]) / 3.0f;
    a.at[1] = (p[1] + p[4] + p[7]) / 3.0f;
    a.at[2] = (p[2] + p[5] + p[8]) / 3.0f;
    normalizeVec3(n, a.normal, upFallback);
  }
  fx.hullAnchorCount = count;
}

void sideDirection(uint32_t side, float out[3]) {
  out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f;
  switch (side) {
  case 1: out[1] = 1.0f; break;  // front
  case 2: out[1] = -1.0f; break; // back
  case 3: out[0] = -1.0f; break; // left
  case 4: out[0] = 1.0f; break;  // right
  case 5: out[2] = 1.0f; break;  // top
  case 6: out[2] = -1.0f; break; // bottom
  default: out[2] = 1.0f; break;
  }
}

bool pickHullImpactPoint(ShipFx& fx, const OsmEvent& ev, float outAt[3], float outNrm[3]) {
  const float upFallback[3] = {0.0f, 0.0f, 1.0f};
  if (ev.size >= sizeof(OsmEvent) && (ev.flags & OSM_HIT_HAS_AT)) {
    memcpy(outAt, ev.at, sizeof(float) * 3);
    normalizeVec3(ev.at, outNrm, upFallback);
    return true;
  }
  ensureHullAnchors(fx);
  if (fx.hullAnchorCount <= 0) return false;
  float dir[3];
  sideDirection(ev.side, dir);
  int best = 0;
  float bestDot = -2.0f;
  for (int i = 0; i < fx.hullAnchorCount; ++i) {
    const HullAnchor& a = fx.hullAnchors[i];
    float d = a.normal[0] * dir[0] + a.normal[1] * dir[1] + a.normal[2] * dir[2];
    if (d > bestDot) {
      bestDot = d;
      best = i;
    }
  }
  memcpy(outAt, fx.hullAnchors[best].at, sizeof(float) * 3);
  memcpy(outNrm, fx.hullAnchors[best].normal, sizeof(float) * 3);
  return true;
}

void triggerHullImpact(ShipFx& fx, const OsmEvent& ev, double now) {
  if (!gOpt.hullEffects) return;
  bool isShieldOnly = (ev.size >= sizeof(OsmEvent)) && ((ev.flags & OSM_HIT_SHIELD) != 0) && (ev.value <= 0.0f);
  if (isShieldOnly) return;

  float at[3] = {};
  float nrm[3] = {0.0f, 0.0f, 1.0f};
  if (!pickHullImpactPoint(fx, ev, at, nrm)) return;

  constexpr int kSparks = 14;
  constexpr int kFlashes = 2;
  constexpr int kSmoke = 6;
  OsmParticle list[kSparks + kFlashes + kSmoke];
  int idx = 0;

  for (int i = 0; i < kSparks; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + nrm[0] * 0.5f + randSigned(fx.rng) * 0.6f;
    p.at[1] = at[1] + nrm[1] * 0.5f + randSigned(fx.rng) * 0.6f;
    p.at[2] = at[2] + nrm[2] * 0.5f + randSigned(fx.rng) * 0.6f;
    float spd = 6.0f + rand01(fx.rng) * 10.0f;
    p.vel[0] = nrm[0] * spd + randSigned(fx.rng) * 5.0f;
    p.vel[1] = nrm[1] * spd + randSigned(fx.rng) * 5.0f;
    p.vel[2] = nrm[2] * spd + randSigned(fx.rng) * 5.0f;
    p.size_start = 0.45f;
    p.size_end = 0.08f;
    p.rgba_start = OSM_RGBA(255, 224, 140, 255);
    p.rgba_end = OSM_RGBA(255, 92, 16, 0);
    p.lifetime = 0.55f + rand01(fx.rng) * 0.55f;
    p.drag = 0.7f;
    p.gravity = 0.0f;
    p.style = OSM_PARTICLE_SPARK;
    list[idx++] = p;
  }
  for (int i = 0; i < kFlashes; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + nrm[0] * 0.8f;
    p.at[1] = at[1] + nrm[1] * 0.8f;
    p.at[2] = at[2] + nrm[2] * 0.8f;
    p.size_start = 2.0f;
    p.size_end = 6.0f;
    p.rgba_start = OSM_RGBA(255, 240, 190, 235);
    p.rgba_end = OSM_RGBA(255, 110, 24, 0);
    p.lifetime = 0.28f + rand01(fx.rng) * 0.12f;
    p.drag = 0.4f;
    p.gravity = 0.0f;
    p.style = OSM_PARTICLE_FLASH;
    list[idx++] = p;
  }
  for (int i = 0; i < kSmoke; ++i) {
    OsmParticle p{};
    p.at[0] = at[0] + nrm[0] * 0.8f + randSigned(fx.rng) * 1.0f;
    p.at[1] = at[1] + nrm[1] * 0.8f + randSigned(fx.rng) * 1.0f;
    p.at[2] = at[2] + nrm[2] * 0.8f + randSigned(fx.rng) * 1.0f;
    float drift = 2.0f + rand01(fx.rng) * 3.0f;
    p.vel[0] = nrm[0] * drift + randSigned(fx.rng) * 1.5f;
    p.vel[1] = nrm[1] * drift + randSigned(fx.rng) * 1.5f;
    p.vel[2] = nrm[2] * drift + randSigned(fx.rng) * 1.5f;
    p.size_start = 1.6f;
    p.size_end = 5.2f;
    p.rgba_start = OSM_RGBA(80, 74, 70, 175);
    p.rgba_end = OSM_RGBA(32, 30, 30, 0);
    p.lifetime = 1.8f + rand01(fx.rng) * 1.4f;
    p.drag = 0.5f;
    p.gravity = 0.0f;
    p.style = OSM_PARTICLE_SMOKE;
    list[idx++] = p;
  }
  osm_particles_emit(fx.ship, list, static_cast<uint32_t>(idx));

  // Record hit location for persistent hull fire when structure drops below threshold.
  int slot = 0;
  double oldest = 1e30;
  for (int i = 0; i < kMaxHullFires; ++i) {
    if (!fx.hullFires[i].active) { slot = i; break; }
    if (!fx.hullFires[i].fromHit) { slot = i; break; }
    if (fx.hullFires[i].startedAt < oldest) { oldest = fx.hullFires[i].startedAt; slot = i; }
  }
  HullFire& hf = fx.hullFires[slot];
  hf.active = true;
  hf.fromHit = true;
  memcpy(hf.at, at, sizeof(at));
  memcpy(hf.normal, nrm, sizeof(nrm));
  hf.startedAt = now;
  hf.lastEmit = -1e9;

  // Exterior flash point light (slots 0..3, aboard_only = 0).
  int fSlot = 0;
  double oldestFlash = 1e30;
  for (int i = 0; i < kMaxFlashes; ++i) {
    if (!fx.flashes[i].active) { fSlot = i; break; }
    if (fx.flashes[i].startAt < oldestFlash) { oldestFlash = fx.flashes[i].startAt; fSlot = i; }
  }
  fx.flashes[fSlot].active = true;
  fx.flashes[fSlot].at[0] = at[0] + nrm[0] * 1.2f;
  fx.flashes[fSlot].at[1] = at[1] + nrm[1] * 1.2f;
  fx.flashes[fSlot].at[2] = at[2] + nrm[2] * 1.2f;
  fx.flashes[fSlot].startAt = now;

  if (gExplosionSound && gOpt.sfxVol > 0.001f) {
    float pitch = 0.85f + rand01(fx.rng) * 0.18f;
    osm_sound_play(gExplosionSound, fx.ship, at, gOpt.sfxVol, pitch, 0);
  }
}

void triggerHitDip(ShipFx& fx, float severity, double now) {
  if (!gOpt.flickers) return;
  severity = clampf(severity, 0.15f, 1.0f);
  fx.dipStart = now;
  fx.dipStrength = severity;
  fx.dipDur = 0.45 + 1.15 * static_cast<double>(severity);
}

void updateRoomLightScale(ShipFx& fx, double now, bool& outActive) {
  float r = 1.0f, g = 1.0f, b = 1.0f;
  bool tintActive = false;

  if (gOpt.alertTint != TINT_OFF && fx.alert != OSM_GREEN) {
    tintActive = true;
    if (fx.alert == OSM_YELLOW) {
      if (gOpt.alertTint == TINT_SUBTLE) {
        r = 1.08f; g = 0.96f; b = 0.78f;
      } else {
        r = 1.20f; g = 0.90f; b = 0.45f;
      }
    } else if (fx.alert == OSM_RED) {
      float pulse = 0.5f + 0.5f * sinf(static_cast<float>(now * 2.0 * kPi * 1.15));
      if (gOpt.alertTint == TINT_SUBTLE) {
        r = 1.02f + 0.10f * pulse;
        g = 0.56f + 0.12f * pulse;
        b = 0.52f + 0.10f * pulse;
      } else {
        r = 0.95f + 0.40f * pulse;
        g = 0.20f + 0.16f * pulse;
        b = 0.16f + 0.12f * pulse;
      }
    }
  }

  bool dipActive = false;
  if (gOpt.flickers && fx.dipDur > 0.0) {
    double age = now - fx.dipStart;
    if (age >= 0.0 && age < fx.dipDur) {
      dipActive = true;
      float t = static_cast<float>(age / fx.dipDur);
      float env = (1.0f - t) * (1.0f - t);
      float flick = 0.5f + 0.5f * sinf(static_cast<float>(age * 47.0)) * cosf(static_cast<float>(age * 29.0));
      float drop = fx.dipStrength * env * (0.45f + 0.4f * flick);
      float mul = clampf(1.0f - drop, 0.15f, 1.0f);
      r *= mul;
      g *= mul;
      b *= mul;
    } else {
      fx.dipDur = 0.0;
    }
  }

  outActive = tintActive || dipActive;
  if (outActive) {
    if (now - fx.lastScaleSent >= kScaleRefreshSec || dipActive) {
      osm_room_light_scale(fx.ship, "", clampf(r, 0.0f, 2.0f), clampf(g, 0.0f, 2.0f), clampf(b, 0.0f, 2.0f));
      fx.lastScaleSent = now;
      fx.scaleActive = true;
    }
  } else if (fx.scaleActive) {
    // Immediately restore normal lighting when alert/dip ends.
    osm_room_light_scale(fx.ship, "", 1.0f, 1.0f, 1.0f);
    fx.lastScaleSent = now;
    fx.scaleActive = false;
  }
}

void updateFlashes(ShipFx& fx, double now, bool& outActive) {
  outActive = false;
  for (int i = 0; i < kMaxFlashes; ++i) {
    if (!fx.flashes[i].active) continue;
    double age = now - fx.flashes[i].startAt;
    if (age < 0.0 || age >= kFlashDurationSec) {
      osm_light_clear(fx.ship, static_cast<uint32_t>(i));
      fx.flashes[i].active = false;
      continue;
    }
    outActive = true;
    float t = static_cast<float>(age / kFlashDurationSec);
    float fall = (1.0f - t) * (1.0f - t);
    OsmLight lt{};
    memcpy(lt.at, fx.flashes[i].at, sizeof(lt.at));
    lt.dir[1] = 1.0f;
    lt.rgb[0] = clampf(3.2f * fall, 0.0f, 4.0f);
    lt.rgb[1] = clampf(1.6f * fall, 0.0f, 4.0f);
    lt.rgb[2] = clampf(0.5f * fall, 0.0f, 4.0f);
    lt.range_ft = 28.0f;
    lt.cos_inner = -1.0f;
    lt.cos_outer = -2.0f;
    lt.aboard_only = 0;
    osm_light_set(fx.ship, static_cast<uint32_t>(i), &lt);
  }
}

void stopFire(ShipFx& fx, int idx) {
  PlasmaFire& f = fx.fires[idx];
  if (!f.active) return;
  if (f.voice) osm_sound_stop(f.voice);
  osm_light_clear(fx.ship, kFireLightBase + static_cast<uint32_t>(idx));
  f = PlasmaFire{};
  f.lastEmit = -1e9;
}

void updatePlasmaFires(ShipFx& fx, double now, bool& outActive) {
  outActive = false;
  if (!gOpt.plasmaFires) {
    for (int i = 0; i < kMaxFires; ++i) stopFire(fx, i);
    return;
  }

  OsmSystem systems[kMaxSystems];
  uint32_t sysCount = osm_systems(fx.ship, systems, sizeof(OsmSystem), kMaxSystems);
  if (sysCount > kMaxSystems) sysCount = kMaxSystems;

  // Select up to kMaxFires most-damaged placed systems below kFireThreshold.
  int chosen[kMaxFires];
  int chosenCount = 0;
  for (uint32_t i = 0; i < sysCount; ++i) {
    if (!systems[i].placed || systems[i].left >= kFireThreshold) continue;
    int insert = chosenCount;
    for (int k = 0; k < chosenCount; ++k) {
      if (systems[i].left < systems[chosen[k]].left) {
        insert = k;
        break;
      }
    }
    if (insert >= kMaxFires) continue;
    int limit = chosenCount < kMaxFires ? chosenCount : (kMaxFires - 1);
    for (int k = limit; k > insert; --k) chosen[k] = chosen[k - 1];
    chosen[insert] = static_cast<int>(i);
    if (chosenCount < kMaxFires) ++chosenCount;
  }

  // Stop fires whose systems are repaired or no longer selected.
  for (int i = 0; i < kMaxFires; ++i) {
    if (!fx.fires[i].active) continue;
    bool keep = false;
    for (int c = 0; c < chosenCount; ++c) {
      const OsmSystem& s = systems[chosen[c]];
      if (s.kind == fx.fires[i].systemKind && s.part == fx.fires[i].partId) {
        keep = true;
        fx.fires[i].left = s.left;
        memcpy(fx.fires[i].at, s.at, sizeof(s.at));
        break;
      }
    }
    if (!keep) stopFire(fx, i);
  }

  // Start new fires for newly damaged systems.
  for (int c = 0; c < chosenCount; ++c) {
    const OsmSystem& s = systems[chosen[c]];
    bool exists = false;
    for (int i = 0; i < kMaxFires; ++i) {
      if (fx.fires[i].active && fx.fires[i].systemKind == s.kind && fx.fires[i].partId == s.part) {
        exists = true;
        break;
      }
    }
    if (exists) continue;
    for (int i = 0; i < kMaxFires; ++i) {
      if (!fx.fires[i].active) {
        PlasmaFire& f = fx.fires[i];
        f.active = true;
        f.systemKind = s.kind;
        f.partId = s.part;
        f.left = s.left;
        memcpy(f.at, s.at, sizeof(s.at));
        f.lastEmit = -1e9;
        if (gCrackleSound && gOpt.sfxVol > 0.001f) {
          f.voice = osm_sound_play(gCrackleSound, fx.ship, f.at, gOpt.sfxVol * 0.55f, 1.0f, 1);
        }
        break;
      }
    }
  }

  // Emit embers, venting sparks, smoke, and update flickering warm lights.
  for (int i = 0; i < kMaxFires; ++i) {
    PlasmaFire& f = fx.fires[i];
    if (!f.active) continue;
    outActive = true;

    float severity = clampf(1.0f - f.left / kFireThreshold, 0.25f, 1.0f);
    float flick = 0.65f + 0.35f * sinf(static_cast<float>(now * 23.0 + i * 2.1)) *
                  cosf(static_cast<float>(now * 37.0 + i * 1.3));
    OsmLight lt{};
    memcpy(lt.at, f.at, sizeof(lt.at));
    lt.at[2] += 0.6f;
    lt.dir[1] = 1.0f;
    lt.rgb[0] = clampf(2.4f * severity * flick, 0.0f, 4.0f);
    lt.rgb[1] = clampf(1.0f * severity * flick, 0.0f, 4.0f);
    lt.rgb[2] = clampf(0.25f * severity * flick, 0.0f, 4.0f);
    lt.range_ft = 18.0f;
    lt.cos_inner = -1.0f;
    lt.cos_outer = -2.0f;
    lt.aboard_only = 1;
    osm_light_set(fx.ship, kFireLightBase + static_cast<uint32_t>(i), &lt);

    if (now - f.lastEmit >= 0.09) {
      f.lastEmit = now;
      OsmParticle batch[4];
      int n = 0;

      // Flame / ember
      OsmParticle flame{};
      flame.at[0] = f.at[0] + randSigned(fx.rng) * 0.5f;
      flame.at[1] = f.at[1] + randSigned(fx.rng) * 0.5f;
      flame.at[2] = f.at[2] + 0.2f;
      flame.vel[0] = randSigned(fx.rng) * 0.7f;
      flame.vel[1] = randSigned(fx.rng) * 0.7f;
      flame.vel[2] = 1.4f + rand01(fx.rng) * 2.0f * severity;
      flame.size_start = 0.55f + 0.35f * severity;
      flame.size_end = 0.1f;
      flame.rgba_start = OSM_RGBA(255, 190, 64, 220);
      flame.rgba_end = OSM_RGBA(220, 48, 12, 0);
      flame.lifetime = 0.35f + rand01(fx.rng) * 0.3f;
      flame.drag = 0.8f;
      flame.gravity = -1.5f;
      flame.style = OSM_PARTICLE_FIRE;
      batch[n++] = flame;

      // Rising smoke
      OsmParticle smoke{};
      smoke.at[0] = f.at[0] + randSigned(fx.rng) * 0.5f;
      smoke.at[1] = f.at[1] + randSigned(fx.rng) * 0.5f;
      smoke.at[2] = f.at[2] + 0.6f;
      smoke.vel[0] = randSigned(fx.rng) * 0.5f;
      smoke.vel[1] = randSigned(fx.rng) * 0.5f;
      smoke.vel[2] = 1.6f + rand01(fx.rng) * 1.2f;
      smoke.size_start = 0.5f;
      smoke.size_end = 1.9f;
      smoke.rgba_start = OSM_RGBA(70, 66, 62, 130);
      smoke.rgba_end = OSM_RGBA(36, 36, 36, 0);
      smoke.lifetime = 1.2f + rand01(fx.rng) * 0.8f;
      smoke.drag = 0.5f;
      smoke.gravity = -0.4f;
      smoke.style = OSM_PARTICLE_SMOKE;
      batch[n++] = smoke;

      // Occasional venting spark
      if (rand01(fx.rng) < 0.45f * severity + 0.15f) {
        OsmParticle spark{};
        spark.at[0] = f.at[0];
        spark.at[1] = f.at[1];
        spark.at[2] = f.at[2] + 0.35f;
        spark.vel[0] = randSigned(fx.rng) * 4.5f;
        spark.vel[1] = randSigned(fx.rng) * 4.5f;
        spark.vel[2] = 2.0f + rand01(fx.rng) * 4.0f;
        spark.size_start = 0.2f;
        spark.size_end = 0.03f;
        spark.rgba_start = OSM_RGBA(255, 240, 180, 255);
        spark.rgba_end = OSM_RGBA(255, 110, 20, 0);
        spark.lifetime = 0.35f + rand01(fx.rng) * 0.3f;
        spark.drag = 1.2f;
        spark.gravity = 12.0f;
        spark.style = OSM_PARTICLE_SPARK;
        batch[n++] = spark;
      }

      osm_particles_emit(fx.ship, batch, static_cast<uint32_t>(n));
    }
  }
}

void updateHullDamageFires(ShipFx& fx, bool hasState, const OsmShipState& st, double now, bool& outActive) {
  outActive = false;
  if (!gOpt.hullEffects || !hasState || !(st.has & OSM_HAS_STRUCTURE) || st.structure >= kHullFireThreshold) {
    for (int i = 0; i < kMaxHullFires; ++i) {
      if (fx.hullFires[i].active) {
        osm_light_clear(fx.ship, kHullFireLightBase + static_cast<uint32_t>(i));
        fx.hullFires[i] = HullFire{};
        fx.hullFires[i].lastEmit = -1e9;
        fx.hullFires[i].startedAt = -1e9;
      }
    }
    return;
  }

  ensureHullAnchors(fx);
  int targetCount = 2;
  if (st.structure < 0.25f) targetCount = 6;
  else if (st.structure < 0.50f) targetCount = 4;

  // Count currently active fires (preferring hit-recorded sites).
  int activeCount = 0;
  for (int i = 0; i < kMaxHullFires; ++i) {
    if (fx.hullFires[i].active) ++activeCount;
  }
  // Fill remaining slots up to targetCount from exterior hull anchors.
  if (activeCount < targetCount && fx.hullAnchorCount > 0) {
    int step = fx.hullAnchorCount / targetCount;
    if (step < 1) step = 1;
    int anchorCursor = 0;
    for (int i = 0; i < kMaxHullFires && activeCount < targetCount; ++i) {
      if (fx.hullFires[i].active) continue;
      const HullAnchor& a = fx.hullAnchors[anchorCursor % fx.hullAnchorCount];
      anchorCursor += step;
      HullFire& hf = fx.hullFires[i];
      hf.active = true;
      hf.fromHit = false;
      memcpy(hf.at, a.at, sizeof(a.at));
      memcpy(hf.normal, a.normal, sizeof(a.normal));
      hf.startedAt = now;
      hf.lastEmit = -1e9;
      ++activeCount;
    }
  }
  // Trim excess non-hit fires if hull was partially repaired.
  for (int i = kMaxHullFires - 1; i >= 0 && activeCount > targetCount; --i) {
    if (fx.hullFires[i].active && !fx.hullFires[i].fromHit) {
      osm_light_clear(fx.ship, kHullFireLightBase + static_cast<uint32_t>(i));
      fx.hullFires[i] = HullFire{};
      --activeCount;
    }
  }
  for (int i = kMaxHullFires - 1; i >= 0 && activeCount > targetCount; --i) {
    if (fx.hullFires[i].active) {
      osm_light_clear(fx.ship, kHullFireLightBase + static_cast<uint32_t>(i));
      fx.hullFires[i] = HullFire{};
      --activeCount;
    }
  }

  float severity = clampf(1.0f - st.structure / kHullFireThreshold, 0.25f, 1.0f);
  for (int i = 0; i < kMaxHullFires; ++i) {
    HullFire& hf = fx.hullFires[i];
    if (!hf.active) continue;
    outActive = true;

    float flick = 0.68f + 0.32f * sinf(static_cast<float>(now * 19.0 + i * 2.7)) *
                  cosf(static_cast<float>(now * 31.0 + i * 1.1));
    OsmLight lt{};
    lt.at[0] = hf.at[0] + hf.normal[0] * 1.0f;
    lt.at[1] = hf.at[1] + hf.normal[1] * 1.0f;
    lt.at[2] = hf.at[2] + hf.normal[2] * 1.0f;
    lt.dir[0] = hf.normal[0];
    lt.dir[1] = hf.normal[1];
    lt.dir[2] = hf.normal[2];
    lt.rgb[0] = clampf(2.8f * severity * flick, 0.0f, 4.0f);
    lt.rgb[1] = clampf(1.1f * severity * flick, 0.0f, 4.0f);
    lt.rgb[2] = clampf(0.25f * severity * flick, 0.0f, 4.0f);
    lt.range_ft = 28.0f + 10.0f * severity;
    lt.cos_inner = -1.0f;
    lt.cos_outer = -2.0f;
    lt.aboard_only = 0;
    osm_light_set(fx.ship, kHullFireLightBase + static_cast<uint32_t>(i), &lt);

    if (now - hf.lastEmit >= 0.10) {
      hf.lastEmit = now;
      OsmParticle batch[3];
      int n = 0;

      // Exterior hull plasma flame
      OsmParticle flame{};
      flame.at[0] = hf.at[0] + hf.normal[0] * 0.4f + randSigned(fx.rng) * 0.8f;
      flame.at[1] = hf.at[1] + hf.normal[1] * 0.4f + randSigned(fx.rng) * 0.8f;
      flame.at[2] = hf.at[2] + hf.normal[2] * 0.4f + randSigned(fx.rng) * 0.8f;
      float fspd = 1.8f + rand01(fx.rng) * 2.8f * severity;
      flame.vel[0] = hf.normal[0] * fspd + randSigned(fx.rng) * 0.8f;
      flame.vel[1] = hf.normal[1] * fspd + randSigned(fx.rng) * 0.8f;
      flame.vel[2] = hf.normal[2] * fspd + randSigned(fx.rng) * 0.8f;
      flame.size_start = 1.2f + 0.8f * severity;
      flame.size_end = 0.25f;
      flame.rgba_start = OSM_RGBA(255, 196, 68, 230);
      flame.rgba_end = OSM_RGBA(210, 42, 10, 0);
      flame.lifetime = 0.45f + rand01(fx.rng) * 0.35f;
      flame.drag = 0.6f;
      flame.gravity = 0.0f;
      flame.style = OSM_PARTICLE_FIRE;
      batch[n++] = flame;

      // Outward venting smoke plume
      OsmParticle smoke{};
      smoke.at[0] = hf.at[0] + hf.normal[0] * 0.8f + randSigned(fx.rng) * 1.0f;
      smoke.at[1] = hf.at[1] + hf.normal[1] * 0.8f + randSigned(fx.rng) * 1.0f;
      smoke.at[2] = hf.at[2] + hf.normal[2] * 0.8f + randSigned(fx.rng) * 1.0f;
      float sspd = 2.2f + rand01(fx.rng) * 2.2f;
      smoke.vel[0] = hf.normal[0] * sspd + randSigned(fx.rng) * 0.9f;
      smoke.vel[1] = hf.normal[1] * sspd + randSigned(fx.rng) * 0.9f;
      smoke.vel[2] = hf.normal[2] * sspd + randSigned(fx.rng) * 0.9f;
      smoke.size_start = 1.4f;
      smoke.size_end = 4.8f;
      smoke.rgba_start = OSM_RGBA(64, 60, 56, 150);
      smoke.rgba_end = OSM_RGBA(28, 28, 28, 0);
      smoke.lifetime = 1.6f + rand01(fx.rng) * 1.2f;
      smoke.drag = 0.35f;
      smoke.gravity = 0.0f;
      smoke.style = OSM_PARTICLE_SMOKE;
      batch[n++] = smoke;

      // Intermittent hull electrical spark
      if (rand01(fx.rng) < 0.40f * severity + 0.10f) {
        OsmParticle spark{};
        spark.at[0] = hf.at[0] + hf.normal[0] * 0.5f;
        spark.at[1] = hf.at[1] + hf.normal[1] * 0.5f;
        spark.at[2] = hf.at[2] + hf.normal[2] * 0.5f;
        float kspd = 5.0f + rand01(fx.rng) * 6.0f;
        spark.vel[0] = hf.normal[0] * kspd + randSigned(fx.rng) * 4.0f;
        spark.vel[1] = hf.normal[1] * kspd + randSigned(fx.rng) * 4.0f;
        spark.vel[2] = hf.normal[2] * kspd + randSigned(fx.rng) * 4.0f;
        spark.size_start = 0.35f;
        spark.size_end = 0.05f;
        spark.rgba_start = OSM_RGBA(255, 244, 190, 255);
        spark.rgba_end = OSM_RGBA(255, 110, 20, 0);
        spark.lifetime = 0.45f + rand01(fx.rng) * 0.3f;
        spark.drag = 0.8f;
        spark.gravity = 0.0f;
        spark.style = OSM_PARTICLE_SPARK;
        batch[n++] = spark;
      }

      osm_particles_emit(fx.ship, batch, static_cast<uint32_t>(n));
    }
  }
}

} // namespace

OSM_NO_DISPLAYS

int osm_mod_start(void) {
  readOptions();
  gNow = 0.0;
  gLastOptionPoll = 0.0;
  for (int i = 0; i < kMaxShips; ++i) gShips[i] = ShipFx{};
  loadSounds();
  osm_log(words::kStarted);
  return 1;
}

void osm_mod_stop(void) {
  for (int i = 0; i < kMaxShips; ++i) {
    if (gShips[i].ship) clearShipFx(gShips[i]);
  }
  freeSounds();
  osm_log(words::kStopped);
}

void osm_event(OsmShip ship, const OsmEvent* event) {
  if (!ship || !event) return;
  ShipFx* fx = findOrAddShip(ship);
  if (!fx) return;

  switch (event->kind) {
  case OSM_EVENT_ALERT: {
    uint32_t nextAlert = static_cast<uint32_t>(event->value + 0.5f);
    if (nextAlert <= OSM_RED) fx->alert = nextAlert;
    break;
  }
  case OSM_EVENT_HIT: {
    float sev = 0.0f;
    if (event->size >= sizeof(OsmEvent) && event->severity > 0.0f) {
      sev = event->severity;
    } else if (event->value > 0.0f) {
      sev = clampf(event->value * 4.0f, 0.2f, 1.0f);
    } else {
      sev = 0.35f;
    }
    triggerHitDip(*fx, sev, gNow);
    triggerHullImpact(*fx, *event, gNow);
    if (sev >= kHeavyHitSeverity) triggerConsoleExplosion(*fx, *event, gNow);
    break;
  }
  case OSM_EVENT_SYSTEM_THRESHOLD:
  case OSM_EVENT_SYSTEM_LOST:
    triggerConsoleExplosion(*fx, *event, gNow);
    break;
  default:
    break;
  }
}

void osm_ship_draw(OsmShip ship, double seconds) {
  if (!ship) return;
  gNow = seconds;
  if (seconds - gLastOptionPoll >= kOptionPollSec) {
    gLastOptionPoll = seconds;
    readOptions();
  }

  ShipFx* fx = findOrAddShip(ship);
  if (!fx) return;

  OsmShipState st{};
  bool hasState = osm_ship_state(ship, &st) != 0;
  if (hasState && (st.has & OSM_HAS_ALERT)) {
    fx->alert = st.alert;
  }

  bool scaleActive = false;
  bool flashActive = false;
  bool fireActive = false;
  bool hullFireActive = false;

  updateRoomLightScale(*fx, seconds, scaleActive);
  updateFlashes(*fx, seconds, flashActive);
  updatePlasmaFires(*fx, seconds, fireActive);
  updateHullDamageFires(*fx, hasState, st, seconds, hullFireActive);

  uint32_t wantPace = (flashActive || fireActive || hullFireActive || (gOpt.flickers && fx->dipDur > 0.0)) ? 30u : 10u;
  if (wantPace != fx->lastPace) {
    fx->lastPace = wantPace;
    osm_ship_pace(ship, wantPace);
  }
}
