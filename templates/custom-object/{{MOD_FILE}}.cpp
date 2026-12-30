// SPDX-License-Identifier: MIT
// Starter custom-object mod (API 1.1): scans #osm1-x-{{MOD_ID}}-steam parts and emits steam particles.
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

#include <stdlib.h>
#include <string.h>

static const char* const kTagPrefix = "#osm1-x-{{MOD_ID}}-steam";
static double gLastEmit = -10.0;

static float parseReach(const char* group) {
  const char* hit = strstr(group, kTagPrefix);
  if (!hit) return 8.0f;
  const char* r = strstr(hit, "-r");
  if (!r) return 8.0f;
  const int val = atoi(r + 2);
  return (val >= 1 && val <= 30) ? (float)val : 8.0f;
}

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}

void osm_ship_draw(OsmShip ship, double seconds) {
  osm_ship_pace(ship, 10);
  if (seconds - gLastEmit < 0.25) return;
  gLastEmit = seconds;

  OsmTaggedPart parts[16];
  const uint32_t count = osm_parts_tagged(ship, kTagPrefix, parts, sizeof(parts[0]), 16);
  const uint32_t limit = count > 16 ? 16 : count;

  for (uint32_t i = 0; i < limit; ++i) {
    const float reach = parseReach(parts[i].group);
    OsmParticle p{};
    p.at[0] = 0.5f * (parts[i].min[0] + parts[i].max[0]);
    p.at[1] = 0.5f * (parts[i].min[1] + parts[i].max[1]);
    p.at[2] = 0.5f * (parts[i].min[2] + parts[i].max[2]);
    p.vel[2] = reach * 0.6f;
    p.size_start = 0.35f;
    p.size_end = 1.6f;
    p.rgba_start = OSM_RGBA(220, 235, 248, 170);
    p.rgba_end = OSM_RGBA(220, 235, 248, 0);
    p.lifetime = 0.9f;
    p.drag = 0.6f;
    p.style = OSM_PARTICLE_SMOKE;
    osm_particles_emit(ship, &p, 1);
  }
}

OSM_NO_DISPLAYS
OSM_NO_EVENTS
