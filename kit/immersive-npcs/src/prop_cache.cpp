// SPDX-License-Identifier: MIT
#include "prop_cache.h"

namespace npc {

bool PropCache::parseOsmmV1(const uint8_t* bytes, size_t len, ParsedOsmmV1& out) {
    // TODO(Writer A)
    (void)bytes;
    (void)len;
    out = ParsedOsmmV1{};
    return false;
}

void PropCache::init(const PackLoader& packs) {
    // TODO(Writer A)
    (void)packs;
}

void PropCache::shutdown() {
    // TODO(Writer A)
    for (uint32_t i = 0; i < kPropCount; ++i) {
        m_meshes[i] = 0u;
    }
}

OsmMesh PropCache::meshFor(PropKind kind) const {
    // TODO(Writer A)
    const uint32_t idx = static_cast<uint32_t>(kind);
    return (idx < kPropCount) ? m_meshes[idx] : 0u;
}

PropKind PropCache::propKindFor(PackageKind pkg, NpcRole role, NpcState state) {
    // TODO(Writer A)
    (void)pkg;
    (void)role;
    (void)state;
    return PropKind::None;
}

} // namespace npc
