// SPDX-License-Identifier: MIT
// What the status display reads of its ship, and what it makes of it, before any of it is drawn.
#pragma once

#include "osm.h"

#include "../shared/draw.h"
#include "status_words.h"

#include <math.h>

namespace reading {

constexpr int kKinds = OSM_SYSTEM_VEHICLE_LANDING + 1; // by OSM_SYSTEM_, from 1
constexpr int kSystems = 128;
constexpr double kHurtSeconds = .45; // a system that has just lost something flares up
constexpr double kHitSeconds = .5;   // a side that is hit flashes

// When the last hit and the last loss were seen. An event has no time: it counts from the draw that follows it.
struct Flashes {
  double hitAt[6], hurtAt[kKinds];
  bool hit[6], hurt[kKinds];
};

inline void open(Flashes& f) {
  f = {};
  for (double& t : f.hitAt) t = -9;
  for (double& t : f.hurtAt) t = -9;
}
inline void event(Flashes& f, const OsmEvent& e) {
  if (e.kind == OSM_EVENT_HIT && e.side >= 1 && e.side <= 6) f.hit[e.side - 1] = true;
  if ((e.kind == OSM_EVENT_SYSTEM_DAMAGED || e.kind == OSM_EVENT_SYSTEM_LOST) && e.system >= 1 && e.system < kKinds) f.hurt[e.system] = true;
}
inline void stamp(Flashes& f, double seconds) {
  for (int i = 0; i < 6; i++)
    if (f.hit[i]) f.hitAt[i] = seconds, f.hit[i] = false;
  for (int i = 0; i < kKinds; i++)
    if (f.hurt[i]) f.hurtAt[i] = seconds, f.hurt[i] = false;
}

// The least that is left of each kind of system; -1 when the ship has none.
inline void leastByKind(OsmShip ship, float least[kKinds]) {
  static OsmSystem list[kSystems];
  uint32_t n = osm_systems(ship, list, sizeof list[0], kSystems);
  if (n > kSystems) n = kSystems;
  for (int i = 0; i < kKinds; i++) least[i] = -1;
  for (uint32_t i = 0; i < n; i++) {
    const OsmSystem& s = list[i];
    if (s.kind < (uint32_t)kKinds && (least[s.kind] < 0 || s.left < least[s.kind])) least[s.kind] = s.left;
  }
}

// What a system's window shows: its light, and a word or two.
struct Window {
  const char* name;
  char word[16];
  int light; // 0: dark, 1: half or less left is not yet reached, 2: a quarter or less is left, 3: a flare
  bool none; // the ship has no such system
  bool off;
};

// `test`: 0 to 1 while the lamps are tried as the display comes up, else below 0.
inline Window window(int kind, const float least[kKinds], const OsmShipState& s, const Flashes& f, double seconds, double test) {
  const float left = least[kind];
  const uint32_t bit = kind == OSM_SYSTEM_POWER_PLANT ? OSM_POWER_PLANT : kind == OSM_SYSTEM_DRIVE ? OSM_DRIVE : kind == OSM_SYSTEM_SENSORS ? OSM_SENSORS : kind == OSM_SYSTEM_SHIELDS ? OSM_SHIELDS : 0;
  Window o = {status_words::kSystems[kind], "", 0, left < 0, false};
  if (o.none) {
    snprintf(o.word, sizeof o.word, "%s", status_words::kNone);
    return o;
  }
  if (left < 1) {
    o.light = left <= .25f ? 2 : 1;
    if (left > 0) draw::percentText(left, o.word, sizeof o.word);
    else snprintf(o.word, sizeof o.word, "%s", status_words::kLost);
  } else if (bit && (s.has & OSM_HAS_ON)) {
    o.off = !(s.on & bit);
    snprintf(o.word, sizeof o.word, "%s", o.off ? status_words::kOff : status_words::kOn);
  }
  if (seconds - f.hurtAt[kind] < kHurtSeconds) o.light = 3;
  if (test >= 0 && fabs(test * 20 - kind) < 1.6) o.light = 3;
  return o;
}

} // namespace reading
