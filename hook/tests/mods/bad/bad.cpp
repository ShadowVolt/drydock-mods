// SPDX-License-Identifier: MIT
// Never comes back from its second draw. In the game's test the process is ended then; in Preview the mod's worker is.
#define OSM_MAIN
#include "osm.h"

static int draws = 0;

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}
void osm_display_open(OsmDisplay, const OsmDisplayInfo*) {}
void osm_display_close(OsmDisplay) {}
void osm_display_draw(OsmDisplay display, double) {
  osm_panel_begin(display, OSM_RGBA(0, 0, 0, 255));
  osm_panel_end();
  if (++draws < 2) return;
  osm_log("does not come back");
  for (volatile int n = 0;; n = n + 1) {}
}
OSM_NO_EVENTS
