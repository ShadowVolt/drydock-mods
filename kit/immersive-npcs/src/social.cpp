// SPDX-License-Identifier: MIT
#include "social.h"

namespace npc {

void SocialGraph::build(uint64_t entity_id, const std::vector<SocialMemberSeed>& members) {
    // TODO(Writer A)
    (void)entity_id;
    (void)members;
    m_ties.clear();
}

void SocialGraph::clear() {
    m_ties.clear();
}

const SocialTies& SocialGraph::tiesFor(uint32_t slot_idx) const {
    // TODO(Writer A)
    (void)slot_idx;
    return m_empty;
}

bool SocialGraph::areTied(uint32_t slot_a, uint32_t slot_b, TieKind* out_kind) const {
    // TODO(Writer A)
    (void)slot_a;
    (void)slot_b;
    if (out_kind) *out_kind = TieKind::None;
    return false;
}

std::string SocialGraph::buildNamedBanter(TieKind kind,
                                          PackageKind pkg,
                                          uint8_t watch_idx,
                                          const std::string& partner_name,
                                          const std::string& recent_event_note,
                                          uint32_t seed) {
    // TODO(Writer A)
    (void)kind;
    (void)pkg;
    (void)watch_idx;
    (void)partner_name;
    (void)recent_event_note;
    (void)seed;
    return {};
}

} // namespace npc
