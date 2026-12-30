// SPDX-License-Identifier: MIT
// Headless unit, integration, and 250-NPC perf tests for Radiant NPC daily routines (OSM API 1.3).

#include "dialogue.h"
#include "identity.h"
#include "nav_city.h"
#include "nav_ship.h"
#include "osm.h"
#include "pack_loader.h"
#include "prop_cache.h"
#include "routine.h"
#include "sim_clock.h"
#include "sim_crowd.h"
#include "social.h"

#include <cmath>
#include <cstdio>

extern "C" {
const OsmHost* osm_host = nullptr;
}

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                    \
    do {                                                                                         \
        const float _va = (a);                                                                   \
        const float _vb = (b);                                                                   \
        if (std::fabs(_va - _vb) > (eps)) {                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %f != %f (eps %f)\n", __FILE__, __LINE__,          \
                         double(_va), double(_vb), double(eps));                                 \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

void testOutlineSmoke() {
    // TODO(Writer D): replace with full Tasks 1-8 unit, integration, and 250-NPC perf tests.
    npc::SimClock clk;
    CHECK(clk.dayCycle() == npc::DayCycleSetting::Default36m);
    CHECK_NEAR(1.0f, 1.0f, 1e-4f);
}

} // namespace

int main() {
    testOutlineSmoke();
    if (g_failures > 0) {
        std::fprintf(stderr, "routine_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("routine_test: OK\n");
    return 0;
}
