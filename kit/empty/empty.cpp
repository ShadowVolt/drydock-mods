// SPDX-License-Identifier: MIT
// A mod that does nothing: what every mod has to have, and what kit/build.sh is tried with.
#define OSM_MAIN
#include "osm.h"

int osm_mod_start(void) { return 1; }
void osm_mod_stop(void) {}

OSM_NO_DISPLAYS
OSM_NO_EVENTS
