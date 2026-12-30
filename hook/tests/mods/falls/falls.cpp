// SPDX-License-Identifier: MIT
// Falls on a thread of its own, half a second after its start: no call into the mod is running then, as with a mixin.
#define OSM_MAIN
#include "osm.h"

#ifdef _WIN32
#include <windows.h>

static DWORD WINAPI fall(void*) {
  Sleep(500);
  *(volatile int*)8 = 1;
  return 0;
}

int osm_mod_start(void) {
  osm_log("will fall");
  return CreateThread(0, 0, fall, 0, 0, 0) != 0;
}
#else
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>

static void* fall(void*) {
  usleep(500000);
  volatile uintptr_t bad = 8;
  *reinterpret_cast<volatile int*>(bad) = 1;
  return nullptr;
}

int osm_mod_start(void) {
  osm_log("will fall");
  pthread_t t;
  if (pthread_create(&t, nullptr, fall, nullptr) != 0) return 0;
  pthread_detach(t);
  return 1;
}
#endif
void osm_mod_stop(void) {}
OSM_NO_DISPLAYS
OSM_NO_EVENTS
