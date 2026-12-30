// SPDX-License-Identifier: MIT
// Deterministic symmetric small-world social ties and named banter builder (OSM API 1.3).
#pragma once

#include "routine.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace npc {

enum class TieKind : uint8_t {
    None = 0,
    Watchmate = 1,
    Coworker = 2,
    Household = 3,
    Friend = 4
};

struct SocialTies {
    uint32_t count = 0;
    uint32_t peer_slot[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
    TieKind kind[3] = { TieKind::None, TieKind::None, TieKind::None };
};

struct SocialMemberSeed {
    uint32_t slot_idx = 0;
    uint8_t watch_idx = 0;
    ShiftKind shift = ShiftKind::WatchAlpha;
    uint32_t home_anchor = 0;
    uint32_t work_anchor = 0;
    bool is_droid = false;
};

class SocialGraph {
public:
    void build(uint64_t entity_id, const std::vector<SocialMemberSeed>& members);
    void clear();
    const SocialTies& tiesFor(uint32_t slot_idx) const;
    bool areTied(uint32_t slot_a, uint32_t slot_b, TieKind* out_kind = nullptr) const;

    static std::string buildNamedBanter(TieKind kind,
                                        PackageKind pkg,
                                        uint8_t watch_idx,
                                        const std::string& partner_name,
                                        const std::string& recent_event_note,
                                        uint32_t seed);

private:
    std::unordered_map<uint32_t, SocialTies> m_ties;
    SocialTies m_empty;
};

} // namespace npc
