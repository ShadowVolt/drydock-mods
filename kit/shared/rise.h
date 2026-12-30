// SPDX-License-Identifier: MIT
// A display with "up" in its options: it rests in its plate, and rises while a player sits at the command station that is nearest to it. The same for all displays of the kit.
#pragma once

#include "osm.h"

#include <math.h>
#include <string.h>

namespace rise {

constexpr double kSeconds = 1.5;   // from the plate to the top
constexpr double kMostStep = .12;  // of a draw that came late, so that the movement doesn't jump
constexpr double kSameBridge = 25.0; // ft: other command stations within this radius of the nearest count as the same bridge
constexpr int kStations = 64;

// All 0 until open(), so that the displays of a mod take no room in its file.
struct Rise {
  bool has;    // the display has "up"
  bool up;     // a player sits in the chair
  double out;  // 0: in the plate, 1: up. Always 1 without "up"
  double last; // the seconds of the draw before, when `drawn`
  bool drawn;
};

inline bool hasWord(const char* words, const char* word) {
  const size_t n = strlen(word);
  for (const char* p = words; (p = strstr(p, word)); p += n)
    if ((p == words || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return true;
  return false;
}

inline void open(Rise& r, const OsmDisplayInfo& info) {
  const bool has = hasWord(info.options, "up");
  r = {has, false, has ? 0.0 : 1.0, 0, false};
}

inline bool moving(const Rise& r) { return r.has && ((r.out > 0 && r.out < 1) || (r.out == 0 && r.up) || (r.out == 1 && !r.up)); }

// Before each draw. Finds the station (osm_stations) and moves `out` by the time that has passed.
// Gives `out`; a display shapes its movement from it with draw::stage. The pace is each display's own affair; moving() says whether it is on its way.
inline double step(Rise& r, const OsmDisplayInfo& info, double seconds) {
  if (r.has) {
    static OsmStation list[kStations];
    uint32_t n = osm_stations(info.ship, list, sizeof list[0], kStations);
    if (n > kStations) n = kStations;
    double near = 1e30;
    int best = -1;
    bool up = false;
    for (uint32_t i = 0; i < n; i++) {
      if (list[i].kind != OSM_STATION_COMMAND) continue;
      const double x = list[i].at[0] - info.at[0], y = list[i].at[1] - info.at[1], z = list[i].at[2] - info.at[2];
      const double far = sqrt(x * x + y * y + z * z);
      if (far < near) near = far, best = (int)i;
    }
    if (best >= 0) {
      const double sameR2 = kSameBridge * kSameBridge;
      for (uint32_t i = 0; i < n; i++) {
        if (list[i].kind != OSM_STATION_COMMAND) continue;
        const double dx = list[i].at[0] - list[best].at[0];
        const double dy = list[i].at[1] - list[best].at[1];
        const double dz = list[i].at[2] - list[best].at[2];
        if (dx * dx + dy * dy + dz * dz <= sameR2 && list[i].who >= OSM_OTHER_PLAYER) {
          up = true;
          break;
        }
      }
    }
    const double passed = r.drawn ? seconds - r.last : 0;
    const double by = fmin(kMostStep, fmax(0.0, passed)) / kSeconds;
    r.out = up ? fmin(1.0, r.out + by) : fmax(0.0, r.out - by);
    r.last = seconds, r.drawn = true, r.up = up;
  }
  return r.out;
}

} // namespace rise
