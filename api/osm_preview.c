// SPDX-License-Identifier: MIT
// Goes into every mod's build for Drydock's Preview, beside the mod's own files. The build for the game leaves it out.
// API 1.1: mirrors the scratch buffer and optional ship_draw export helper for Preview WASM builds.
#if defined(__wasm__)
#include <stdint.h>
#include "osm.h"

// The place in the mod's memory where the host lays the struct that a call is about, for as long as the call lasts: 0 when it
// needs more than there is. Kept compact at 4096 bytes: mod-to-host calls read directly from linear memory, so only
// host-to-mod push payloads use this buffer.
static _Alignas(16) uint8_t scratch[4096];
_Static_assert(sizeof(OsmShipState) <= sizeof(scratch), "OsmShipState exceeds scratch");
_Static_assert(sizeof(OsmDisplayInfo) <= sizeof(scratch), "OsmDisplayInfo exceeds scratch");
_Static_assert(sizeof(OsmEvent) <= sizeof(scratch), "OsmEvent exceeds scratch");
_Static_assert(sizeof(OsmDialogueCard) <= sizeof(scratch), "OsmDialogueCard exceeds scratch");
__attribute__((export_name("osm_mod_scratch"))) uint32_t osm_mod_scratch(uint32_t bytes) {
  return bytes <= sizeof scratch ? (uint32_t)(uintptr_t)scratch : 0;
}

// The host calls it once, before osm_mod_start. It runs the constructors of C++. Without it the linker would run them again
// at every call from the host.
extern void __wasm_call_ctors(void);
__attribute__((export_name("_initialize"))) void osm_initialize(void) { __wasm_call_ctors(); }

// Mirror the API 1.1 osm_image_decode host import signature (module "osm", matching api/osm.h).
__attribute__((import_module("osm"), import_name("osm_image_decode")))
extern uint32_t osm_image_decode(const uint8_t* data, uint32_t len, uint32_t* out_w, uint32_t* out_h, uint8_t* out_rgba, uint32_t max_bytes);

// The C library's snprintf brings this import along and never calls it. A mod reaches nothing but the API: 52 is ENOSYS.
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_poll_oneoff(int32_t in, int32_t out, int32_t count, int32_t events) {
  (void)in, (void)out, (void)count, (void)events;
  return 52;
}

// wasi-sdk libc++/libc++abi reference fd_close/fd_seek/fd_write through abort/stdio paths that never run in a mod;
// stub those imports to ENOSYS (52) so C++17 mods stay strictly on "osm" host imports.
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_close(int32_t fd) {
  (void)fd;
  return 52;
}
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_seek(int32_t fd, int64_t offset, int32_t whence, int32_t retptr0) {
  (void)fd, (void)offset, (void)whence, (void)retptr0;
  return 52;
}
__attribute__((weak)) int32_t __imported_wasi_snapshot_preview1_fd_write(int32_t fd, int32_t iovs, int32_t iovs_len, int32_t retptr0) {
  (void)fd, (void)iovs, (void)iovs_len, (void)retptr0;
  return 52;
}
#endif
