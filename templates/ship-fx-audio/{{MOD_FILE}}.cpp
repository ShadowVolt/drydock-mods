// SPDX-License-Identifier: MIT
// Starter ship-level FX and audio mod (API 1.1).
#define OSM_MAIN
#define OSM_HAS_SHIP_DRAW
#include "osm.h"

static double gLastEmit = -10.0;

int osm_mod_start(void) {
  osm_log("{{MOD_ID}} started");
  return 1;
}

void osm_mod_stop(void) {}

void osm_event(OsmShip ship, const OsmEvent* event) {
  if (event->kind == OSM_EVENT_ALERT && event->value == (float)OSM_RED) {
    osm_log("Red alert detected");
  }
  (void)ship;
}

void osm_ship_draw(OsmShip ship, double seconds) {
  osm_ship_pace(ship, 10);
  if (seconds - gLastEmit < 1.0) return;
  gLastEmit = seconds;

  OsmShipState state;
  if (!osm_ship_state(ship, &state)) return;
  if ((state.has & OSM_HAS_ALERT) && state.alert == OSM_RED) {
    OsmParticle p{};
    p.at[2] = 2.0f;
    p.vel[2] = 1.5f;
    p.size_start = 0.4f;
    p.size_end = 1.2f;
    p.rgba_start = OSM_RGBA(255, 90, 40, 200);
    p.rgba_end = OSM_RGBA(255, 60, 20, 0);
    p.lifetime = 0.8f;
    p.style = OSM_PARTICLE_SPARK;
    osm_particles_emit(ship, &p, 1);
  }
}

OSM_NO_DISPLAYS
