// SPDX-License-Identifier: MIT
// Per-tick work budget shared by StreetNet and ShipNav room-grid builders.
// Uses a monotonic clock on native targets and a deterministic unit count on WASM and in tests.
#pragma once

#if !defined(__wasm__)
#include <chrono>
#endif
#include <cstdint>

namespace npc {

class WorkBudget {
public:
    static WorkBudget micros(uint32_t us, uint32_t fallback_units) {
        WorkBudget b;
#if defined(__wasm__)
        (void)us;
        b.m_left = fallback_units;
#else
        (void)fallback_units;
        b.m_timed = true;
        b.m_end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
#endif
        return b;
    }

    static WorkBudget units(uint32_t n) {
        WorkBudget b;
        b.m_left = n;
        return b;
    }

    // False once the budget is used up. `units` is a rough cost, about 0.1 microseconds each.
    bool spend(uint32_t units) {
        if (m_over) return false;
#if !defined(__wasm__)
        if (m_timed) {
            if (m_untilCheck > units) {
                m_untilCheck -= units;
                return true;
            }
            m_untilCheck = 60u;
            m_over = std::chrono::steady_clock::now() >= m_end;
            return !m_over;
        }
#endif
        if (m_left <= units) {
            m_left = 0;
            m_over = true;
            return false;
        }
        m_left -= units;
        return true;
    }

    bool exhausted() const { return m_over; }

private:
    bool m_over = false;
    uint32_t m_left = 0;
#if !defined(__wasm__)
    bool m_timed = false;
    uint32_t m_untilCheck = 0;
    std::chrono::steady_clock::time_point m_end;
#endif
};

} // namespace npc
