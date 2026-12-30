// SPDX-License-Identifier: MIT
// Internal dispatch declarations for the unified Ship Displays mod.
#pragma once

#include "osm.h"

#include <stddef.h>

namespace disp_info {
// Safely read API 1.2 trailing OsmDisplayInfo fields across host ABI versions.
inline float raiseFt(const OsmDisplayInfo& info) {
  if (info.size >= offsetof(OsmDisplayInfo, raise_ft) + sizeof(info.raise_ft) && info.raise_ft > 0.0f)
    return info.raise_ft;
  return 0.0f;
}
inline bool hasHoloFlag(const OsmDisplayInfo& info) {
  return info.size >= offsetof(OsmDisplayInfo, holo) + sizeof(info.holo) && info.holo != 0;
}
} // namespace disp_info

namespace disp_status {
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
void event(OsmShip ship, const OsmEvent* event);
} // namespace disp_status

namespace disp_damage {
int start();
void stop();
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
} // namespace disp_damage

namespace disp_radar {
int start();
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
} // namespace disp_radar

namespace disp_tactical {
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
void event(OsmShip ship, const OsmEvent* event);
} // namespace disp_tactical

namespace disp_nav {
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
void event(OsmShip ship, const OsmEvent* event);
} // namespace disp_nav

namespace disp_ftl {
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
void event(OsmShip ship, const OsmEvent* event);
} // namespace disp_ftl

namespace disp_navmap {
int start();
void open(OsmDisplay display, const OsmDisplayInfo* info);
void close(OsmDisplay display);
void draw(OsmDisplay display, double seconds);
} // namespace disp_navmap
