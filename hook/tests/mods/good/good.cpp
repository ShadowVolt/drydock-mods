// SPDX-License-Identifier: MIT
// Says each call it gets, and draws one filled panel.
#define OSM_MAIN
#include "osm.h"

int osm_mod_start(void) {
  osm_log("start");
  return 1;
}
void osm_mod_stop(void) { osm_log("stop"); }
void osm_display_open(OsmDisplay, const OsmDisplayInfo* info) {
  osm_log("open");
  osm_log(info->kind);
}
void osm_display_close(OsmDisplay) { osm_log("close"); }
void osm_display_draw(OsmDisplay display, double) {
  osm_log("draw");
  osm_panel_begin(display, OSM_RGBA(10, 20, 30, 255));
  osm_panel_rect(0, 0, 100, 100, 0, OSM_RGBA(255, 0, 0, 255));
  osm_panel_end();
}
OSM_NO_EVENTS
