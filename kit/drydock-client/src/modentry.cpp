// SPDX-License-Identifier: MIT
#define OSM_MAIN
#include "osm.h"
#include "osm_native.h"

#include "controller.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#endif

namespace {
HookController* g_controller = nullptr;
} // namespace

int osm_mod_start(void)
{
#ifdef _WIN32
    if (GetModuleHandleW(L"drydocklibraryhook.dll") != nullptr) {
        if (osm_host)
            osm_log("drydocklibraryhook.dll is already loaded; staying idle");
        return 1;
    }
#elif defined(__linux__)
    if (void* existing = dlopen("libdrydocklibraryhook.so", RTLD_NOLOAD | RTLD_NOW)) {
        dlclose(existing);
        if (osm_host)
            osm_log("libdrydocklibraryhook.so is already loaded; staying idle");
        return 1;
    }
#endif
    if (!g_controller)
        g_controller = new HookController;
    return 1;
}

void osm_mod_stop(void)
{
    delete g_controller;
    g_controller = nullptr;
}

OSM_NO_DISPLAYS
OSM_NO_EVENTS
