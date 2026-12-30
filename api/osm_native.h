// SPDX-License-Identifier: MIT
// Mixins: what a mod in the game may do beside the API of osm.h. Only for mods with "mixins" in `uses`. A mod with
// mixins is bound to the versions of the game it was checked on, and off on any other.
//
// The same source builds for Drydock's Preview, where there is no game to change: every call here answers 0, and the rest of
// the mod runs.
//
// All of these belong in osm_mod_start. A mixin is in place once all mods have started.
#ifndef OSM_NATIVE_H
#define OSM_NATIVE_H

#include "osm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `function`: the exact name in the game's own symbol table, as `mixins` in mod.json has it. `mine` is called in the game's
 * place, with the same arguments and the same way of calling. `*next` is where `mine` goes on: the next mod's mixin, and
 * at last the game's own function. It may change until all mods have started, so read it at each call.
 * 0: refused, and the log says why. The rest of the mod can go on. */
static inline int osm_mixin(const char* function, void* mine, void** next);

/* Changes `size` bytes of the game's code at `at`, and only where `expect` still stands. For a fix inside a function.
 * A mod can change its own place again, as to put it back; a place that another has changed, or a function that has a mixin, it can't.
 * It may also come after osm_mod_start.
 * 0: refused, nothing is written, and the log says why. */
static inline int osm_patch(uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size);

/* The handle for a ship that a mixin was given by the game, for osm_ship_state and the others. It may be asked on any
 * thread. 0 for what is no ship. */
static inline OsmShip osm_ship_of(const void* ship);

#if defined(__wasm__)

static inline int osm_mixin(const char* function, void* mine, void** next) {
  (void)function, (void)mine, (void)next;
  return 0;
}
static inline int osm_patch(uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size) {
  (void)at, (void)expect, (void)bytes, (void)size;
  return 0;
}
static inline OsmShip osm_ship_of(const void* ship) {
  (void)ship;
  return 0;
}

#else

typedef struct OsmNative {
  uint32_t size;
  uint32_t version; /* OSM_API_VERSION of the host */
  void* self;
  int (*mixin)(void* self, const char* function, void* mine, void** next);
  int (*patch)(void* self, uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size);
  OsmShip (*ship_of)(void* self, const void* ship);
} OsmNative;

/* The second export of a mod with mixins. The host calls it after osm_mod_entry and before osm_mod_start. */
OSM_EXPORT void osm_mod_native(const OsmNative* native);
typedef void (*OsmModNative)(const OsmNative* native);

extern const OsmNative* osm_native; /* 0 for a mod without "mixins" in `uses` */

static inline int osm_mixin(const char* function, void* mine, void** next) { return osm_native ? osm_native->mixin(osm_native->self, function, mine, next) : 0; }
static inline int osm_patch(uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size) { return osm_native ? osm_native->patch(osm_native->self, at, expect, bytes, size) : 0; }
static inline OsmShip osm_ship_of(const void* ship) { return osm_native ? osm_native->ship_of(osm_native->self, ship) : 0; }

#if defined(OSM_MAIN)
const OsmNative* osm_native = 0;
void osm_mod_native(const OsmNative* native) {
  if (native->version >> 16 == OSM_API_MAJOR && native->size >= sizeof(OsmNative)) osm_native = native;
}
#endif

#endif

#ifdef __cplusplus
}

/* The three ways to put a mixin in, for C++17. `signature` is the game function's, as in void(void* ship, int alert), with
 * the object itself first for a member function. Pass what the game passes by reference as a pointer, and an object that the game
 * returns through memory as the way of calling has it.
 *
 *   OSM_BEFORE(function, signature, mine)   mine(arguments...) runs, then the game.
 *   OSM_AFTER(function, signature, mine)    the game runs, then mine(arguments...), or mine(result, arguments...) where there is
 *                                           a result. The game's result stands.
 *   OSM_AROUND(function, signature, mine)   mine(next, arguments...) runs in the game's place, and its result stands. It calls
 *                                           next(arguments...) or not.
 *
 * Each answers as osm_mixin does. One `mine` is for one function. */
#define OSM_BEFORE(function, signature, mine) (osm_put<mine, signature>::before(function))
#define OSM_AFTER(function, signature, mine) (osm_put<mine, signature>::after(function))
#define OSM_AROUND(function, signature, mine) (osm_put<mine, signature>::around(function))

template <auto Mine, class Signature> struct osm_put;
template <class A, class B> struct osm_is_same { static constexpr bool value = false; };
template <class A> struct osm_is_same<A, A> { static constexpr bool value = true; };

template <auto Mine, class R, class... A> struct osm_put<Mine, R(A...)> {
  using Next = R (*)(A...);
  static inline void* next = nullptr;
  static R go(A... a) { return reinterpret_cast<Next>(next)(a...); }

  static R runBefore(A... a) {
    Mine(a...);
    return go(a...);
  }
  static R runAfter(A... a) {
    if constexpr (osm_is_same<R, void>::value) {
      go(a...);
      Mine(a...);
    } else {
      R r = go(a...);
      Mine(r, a...);
      return r;
    }
  }
  static R runAround(A... a) { return Mine(reinterpret_cast<Next>(next), a...); }

  static int before(const char* function) { return osm_mixin(function, reinterpret_cast<void*>(&runBefore), &next); }
  static int after(const char* function) { return osm_mixin(function, reinterpret_cast<void*>(&runAfter), &next); }
  static int around(const char* function) { return osm_mixin(function, reinterpret_cast<void*>(&runAround), &next); }
};
#endif

#endif
