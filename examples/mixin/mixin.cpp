// SPDX-License-Identifier: MIT
// A mod with a mixin: writes one line into the log each time a ship's alert is set.
#define OSM_MAIN
#include "osm.h"
#include "osm_native.h"

#include <stdio.h>

// DaSc::SetAlertCondition(AuDef::ALERT_CONDITION), a member function: the ship comes first. The game may call it on any thread.
static const char* const kSetAlert = "_ZN4DaSc17SetAlertConditionEN5AuDef15ALERT_CONDITIONE";

static void alertIsSet(void* ship, int alert) {
  static const char* const kAlerts[] = {"green", "yellow", "red"};
  OsmShipState state;
  const bool known = osm_ship_state(osm_ship_of(ship), &state) && state.has & OSM_HAS_NAME;
  char line[128];
  snprintf(line, sizeof line, "%s: alert %s", known ? state.name : "A ship", alert >= 0 && alert < 3 ? kAlerts[alert] : "?");
  osm_log(line);
}

int osm_mod_start(void) {
  if (!OSM_BEFORE(kSetAlert, void(void*, int), alertIsSet)) osm_log("The mixin is off.");
  return 1;
}
void osm_mod_stop(void) {}

OSM_NO_DISPLAYS
OSM_NO_EVENTS
