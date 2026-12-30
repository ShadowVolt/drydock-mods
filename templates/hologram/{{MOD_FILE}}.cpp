// SPDX-License-Identifier: MIT
// Starter 3D hologram display mod (API 1.1).
#define OSM_MAIN
#include "osm.h"

#include <math.h>

static OsmDisplayInfo gInfo;

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}

void osm_display_open(OsmDisplay display, const OsmDisplayInfo* info) {
  gInfo = *info;
  osm_pace(display, 30);
}

void osm_display_close(OsmDisplay display) { (void)display; }

void osm_display_draw(OsmDisplay display, double seconds) {
  const float r = 0.75f;
  const float z = 1.25f;
  const float a = (float)(seconds * 0.8);
  float ring[15];
  for (int i = 0; i < 5; ++i) {
    const float th = a + (float)i * 1.5707963f;
    ring[i * 3 + 0] = cosf(th) * r;
    ring[i * 3 + 1] = sinf(th) * r;
    ring[i * 3 + 2] = z;
  }

  osm_scene_begin(display);
  osm_scene_lines(ring, 5, 2.0f, OSM_RGBA(70, 210, 255, 220));
  osm_scene_text(0.0f, 0.0f, z + 0.6f, 0.28f, OSM_AT_MIDDLE | OSM_BOLD, OSM_RGBA(180, 240, 255, 255), "{{MOD_NAME}}");
  osm_scene_end();
}

OSM_NO_EVENTS
