// SPDX-License-Identifier: MIT
// Draws a panel, though "panels" isn't in its `uses`.
#define OSM_MAIN
#include "osm.h"

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}
void osm_display_open(OsmDisplay, const OsmDisplayInfo*) {}
void osm_display_close(OsmDisplay) {}
void osm_display_draw(OsmDisplay display, double) {
  osm_panel_begin(display, OSM_RGBA(255, 255, 255, 255));
  osm_panel_end();
}
OSM_NO_EVENTS
