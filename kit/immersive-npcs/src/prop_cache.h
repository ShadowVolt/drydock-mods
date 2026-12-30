// SPDX-License-Identifier: MIT
// Hand-held prop OSMM v1 parser, OsmMesh cache, and package/state prop mapping (OSM API 1.3).
#pragma once

#include "osm.h"
#include "pack_loader.h"
#include "routine.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace npc {

enum class PropKind : uint8_t {
    None = 0,
    Mug = 1,
    Datapad = 2,
    Wrench = 3,
    Crate = 4
};

struct ParsedOsmmV1 {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint32_t> indices;
};

class PropCache {
public:
    static constexpr uint32_t kPropCount = 5u;

    static bool parseOsmmV1(const uint8_t* bytes, size_t len, ParsedOsmmV1& out);

    void init(const PackLoader& packs);
    void shutdown();
    OsmMesh meshFor(PropKind kind) const;

    static PropKind propKindFor(PackageKind pkg, NpcRole role, NpcState state);

private:
    OsmMesh m_meshes[kPropCount] = { 0u, 0u, 0u, 0u, 0u };
};

} // namespace npc
