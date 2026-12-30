// SPDX-License-Identifier: MIT
// Starter 2D display-panel mod (API 1.1).
#define OSM_MAIN
#include "osm.h"

#include <stdio.h>

static OsmDisplayInfo gInfo;

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}

void osm_display_open(OsmDisplay display, const OsmDisplayInfo* info) {
  gInfo = *info;
  osm_pace(display, 10);
}

void osm_display_close(OsmDisplay display) { (void)display; }

void osm_display_draw(OsmDisplay display, double seconds) {
  (void)seconds;
  const float w = (float)gInfo.px_w;
  const float h = (float)gInfo.px_h;
  OsmShipState state;
  const int has = osm_ship_state(gInfo.ship, &state);

  osm_panel_begin(display, OSM_RGBA(10, 18, 30, 255));
  osm_panel_rect(24.0f, 24.0f, w - 48.0f, h - 48.0f, 12.0f, OSM_RGBA(18, 34, 54, 255));
  osm_panel_text(w * 0.5f, h * 0.28f, h * 0.12f, OSM_AT_MIDDLE | OSM_BOLD, OSM_RGBA(90, 200, 255, 255), "{{MOD_NAME}}");

  if (has && (state.has & OSM_HAS_STRUCTURE)) {
    char line[64];
    snprintf(line, sizeof line, "HULL %d%%", (int)(state.structure * 100.0f + 0.5f));
    osm_panel_text(w * 0.5f, h * 0.56f, h * 0.14f, OSM_AT_MIDDLE | OSM_BOLD, OSM_RGBA(230, 245, 255, 255), line);
  }
  osm_panel_end();
}

OSM_NO_EVENTS
