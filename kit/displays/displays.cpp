// SPDX-License-Identifier: MIT
// Unified Ship Displays mod: dispatches status, tactical, nav, ftl, sensmap (3D Radar),
// damagemap (3D Damage Map), and navmap (3D Navmap) from a single mod binary.
#define OSM_MAIN
#include "osm.h"

#include "displays.h"

#include <string.h>

namespace {

enum class Kind : uint8_t { None, Status, Damage, Radar, Tactical, Nav, Ftl, Navmap };

constexpr int kSlots = 256;

struct Slot {
  OsmDisplay id = 0;
  Kind kind = Kind::None;
};

Slot slots[kSlots];

Slot* findSlot(OsmDisplay id) {
  for (Slot& s : slots)
    if (s.id == id) return &s;
  return nullptr;
}

Kind kindFromName(const char* name) {
  if (!name) return Kind::None;
  if (strcmp(name, "status") == 0) return Kind::Status;
  if (strcmp(name, "damagemap") == 0) return Kind::Damage;
  if (strcmp(name, "sensmap") == 0) return Kind::Radar;
  if (strcmp(name, "tactical") == 0) return Kind::Tactical;
  if (strcmp(name, "nav") == 0) return Kind::Nav;
  if (strcmp(name, "ftl") == 0) return Kind::Ftl;
  if (strcmp(name, "navmap") == 0) return Kind::Navmap;
  return Kind::None;
}

} // namespace

int osm_mod_start(void) {
  for (Slot& s : slots) s = {};
  if (!disp_damage::start()) return 0;
  if (!disp_radar::start()) return 0;
  if (!disp_navmap::start()) return 0;
  return 1;
}

void osm_mod_stop(void) {
  disp_damage::stop();
  for (Slot& s : slots) s = {};
}

void osm_display_open(OsmDisplay display, const OsmDisplayInfo* info) {
  if (!info) return;
  const Kind kind = kindFromName(info->kind);
  if (kind == Kind::None) return;
  Slot* slot = findSlot(0);
  if (!slot) return;
  slot->id = display;
  slot->kind = kind;
  switch (kind) {
    case Kind::Status: disp_status::open(display, info); break;
    case Kind::Damage: disp_damage::open(display, info); break;
    case Kind::Radar: disp_radar::open(display, info); break;
    case Kind::Tactical: disp_tactical::open(display, info); break;
    case Kind::Nav: disp_nav::open(display, info); break;
    case Kind::Ftl: disp_ftl::open(display, info); break;
    case Kind::Navmap: disp_navmap::open(display, info); break;
    case Kind::None: break;
  }
}

void osm_display_close(OsmDisplay display) {
  Slot* slot = findSlot(display);
  if (!slot) return;
  const Kind kind = slot->kind;
  slot->id = 0;
  slot->kind = Kind::None;
  switch (kind) {
    case Kind::Status: disp_status::close(display); break;
    case Kind::Damage: disp_damage::close(display); break;
    case Kind::Radar: disp_radar::close(display); break;
    case Kind::Tactical: disp_tactical::close(display); break;
    case Kind::Nav: disp_nav::close(display); break;
    case Kind::Ftl: disp_ftl::close(display); break;
    case Kind::Navmap: disp_navmap::close(display); break;
    case Kind::None: break;
  }
}

void osm_display_draw(OsmDisplay display, double seconds) {
  const Slot* slot = findSlot(display);
  if (!slot) return;
  switch (slot->kind) {
    case Kind::Status: disp_status::draw(display, seconds); break;
    case Kind::Damage: disp_damage::draw(display, seconds); break;
    case Kind::Radar: disp_radar::draw(display, seconds); break;
    case Kind::Tactical: disp_tactical::draw(display, seconds); break;
    case Kind::Nav: disp_nav::draw(display, seconds); break;
    case Kind::Ftl: disp_ftl::draw(display, seconds); break;
    case Kind::Navmap: disp_navmap::draw(display, seconds); break;
    case Kind::None: break;
  }
}

void osm_event(OsmShip ship, const OsmEvent* event) {
  if (!event) return;
  disp_status::event(ship, event);
  disp_tactical::event(ship, event);
  disp_nav::event(ship, event);
  disp_ftl::event(ship, event);
}
