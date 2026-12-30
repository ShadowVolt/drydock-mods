// SPDX-License-Identifier: MIT
#include "prop_cache.h"

#include <cmath>
#include <cstring>
#include <string>

namespace npc {

namespace {

constexpr uint32_t kMaxOsmmVertices = 65536u;
constexpr uint32_t kMaxOsmmIndices = 196608u;
constexpr uint32_t kMaxPropFileBytes = 4194304u;   // 4 MiB per file cap
constexpr uint32_t kMaxTexDim = 2048u;
constexpr uint64_t kMaxTexRgbaBytes = 16777216ull; // 16 MiB RGBA cap

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

float readF32LE(const uint8_t* p) {
    const uint32_t bits = readU32LE(p);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

std::string replaceOsmmWithPng(const std::string& osmm_file) {
    const size_t n = osmm_file.size();
    if (n >= 5u && osmm_file.compare(n - 5u, 5u, ".osmm") == 0) {
        return osmm_file.substr(0, n - 5u) + ".png";
    }
    return osmm_file + ".png";
}

uint32_t safePackFile(const char* pack_id, const char* file, uint8_t* out, uint32_t most) {
#if defined(__wasm__)
    return osm_pack_file(pack_id, file, out, most);
#else
    if (!osm_host || !osm_host->pack_file) return 0u;
    return osm_pack_file(pack_id, file, out, most);
#endif
}

uint32_t safeImageDecode(const uint8_t* data, uint32_t len,
                         uint32_t* out_w, uint32_t* out_h,
                         uint8_t* out_rgba, uint32_t max_bytes) {
#if defined(__wasm__)
    return osm_image_decode(data, len, out_w, out_h, out_rgba, max_bytes);
#else
    if (!osm_host || !osm_host->image_decode) return 0u;
    return osm_image_decode(data, len, out_w, out_h, out_rgba, max_bytes);
#endif
}

OsmMesh safeMeshCreate(const OsmMeshDesc* desc) {
#if defined(__wasm__)
    return osm_mesh_create(desc);
#else
    if (!osm_host || !osm_host->mesh_create) return 0u;
    return osm_mesh_create(desc);
#endif
}

void safeMeshFree(OsmMesh mesh) {
    if (mesh == 0u) return;
#if defined(__wasm__)
    osm_mesh_free(mesh);
#else
    if (osm_host && osm_host->mesh_free) {
        osm_mesh_free(mesh);
    }
#endif
}

} // namespace

bool PropCache::parseOsmmV1(const uint8_t* bytes, size_t len, ParsedOsmmV1& out) {
    out = ParsedOsmmV1{};
    if (!bytes || len < 16u) return false;
    if (std::memcmp(bytes, "OSMM", 4u) != 0) return false;

    const uint32_t version = readU32LE(bytes + 4u);
    const uint32_t v_count = readU32LE(bytes + 8u);
    const uint32_t i_count = readU32LE(bytes + 12u);

    if (version != 1u) return false;
    if (v_count < 1u || v_count > kMaxOsmmVertices) return false;
    if (i_count < 3u || i_count > kMaxOsmmIndices || (i_count % 3u) != 0u) return false;

    const uint64_t expected_bytes = 16ull +
                                    static_cast<uint64_t>(v_count) * 32ull +
                                    static_cast<uint64_t>(i_count) * 4ull;
    if (static_cast<uint64_t>(len) < expected_bytes) return false;

    const size_t pos_off = 16u;
    const size_t norm_off = pos_off + static_cast<size_t>(v_count) * 12u;
    const size_t uv_off = norm_off + static_cast<size_t>(v_count) * 12u;
    const size_t idx_off = uv_off + static_cast<size_t>(v_count) * 8u;

    ParsedOsmmV1 parsed;
    parsed.positions.resize(static_cast<size_t>(v_count) * 3u);
    parsed.normals.resize(static_cast<size_t>(v_count) * 3u);
    parsed.uvs.resize(static_cast<size_t>(v_count) * 2u);
    parsed.indices.resize(static_cast<size_t>(i_count));

    for (size_t i = 0; i < parsed.positions.size(); ++i) {
        const float f = readF32LE(bytes + pos_off + i * 4u);
        if (!std::isfinite(f)) return false;
        parsed.positions[i] = f;
    }
    for (size_t i = 0; i < parsed.normals.size(); ++i) {
        const float f = readF32LE(bytes + norm_off + i * 4u);
        if (!std::isfinite(f)) return false;
        parsed.normals[i] = f;
    }
    for (size_t i = 0; i < parsed.uvs.size(); ++i) {
        const float f = readF32LE(bytes + uv_off + i * 4u);
        if (!std::isfinite(f)) return false;
        parsed.uvs[i] = f;
    }
    for (size_t i = 0; i < parsed.indices.size(); ++i) {
        const uint32_t idx = readU32LE(bytes + idx_off + i * 4u);
        if (idx >= v_count) return false;
        parsed.indices[i] = idx;
    }

    out = std::move(parsed);
    return true;
}

void PropCache::init(const PackLoader& packs) {
    shutdown();

#if !defined(__wasm__)
    if (!osm_host || !osm_host->pack_file || !osm_host->mesh_create) {
        return;
    }
#endif

    struct PropSpec {
        PropKind kind;
        const char* default_file;
    };
    const PropSpec kSpecs[4] = {
        { PropKind::Mug,     "prop_mug.osmm"     },
        { PropKind::Datapad, "prop_datapad.osmm" },
        { PropKind::Wrench,  "prop_wrench.osmm"  },
        { PropKind::Crate,   "prop_crate.osmm"   }
    };

    std::vector<uint8_t> file_buf(kMaxPropFileBytes);
    std::vector<uint8_t> png_buf;
    std::vector<uint8_t> rgba_buf;

    for (const auto& spec : kSpecs) {
        std::string pack_id = PackLoader::kBuiltinPackId;
        std::string osmm_file = spec.default_file;

        // Last matching filename in PackLoader::props() wins (honoring priority-layered overrides).
        for (const auto& ref : packs.props()) {
            if (ref.file == spec.default_file && !ref.pack_id.empty()) {
                pack_id = ref.pack_id;
                osmm_file = ref.file;
            }
        }

        const uint32_t got = safePackFile(pack_id.c_str(), osmm_file.c_str(),
                                          file_buf.data(), kMaxPropFileBytes);
        if (got == 0u || got > kMaxPropFileBytes) {
            continue;
        }

        ParsedOsmmV1 parsed;
        if (!parseOsmmV1(file_buf.data(), got, parsed)) {
            continue;
        }

        // Decode paired .png texture if available; falls back cleanly to untextured on failure.
        bool has_tex = false;
        uint32_t tex_w = 0u;
        uint32_t tex_h = 0u;
        const std::string png_file = replaceOsmmWithPng(osmm_file);
        if (png_buf.empty()) {
            png_buf.resize(kMaxPropFileBytes);
        }
        uint32_t png_got = safePackFile(pack_id.c_str(), png_file.c_str(),
                                        png_buf.data(), kMaxPropFileBytes);
        if ((png_got == 0u || png_got > kMaxPropFileBytes) &&
            pack_id != PackLoader::kBuiltinPackId) {
            png_got = safePackFile(PackLoader::kBuiltinPackId, png_file.c_str(),
                                   png_buf.data(), kMaxPropFileBytes);
        }
        if (png_got > 0u && png_got <= kMaxPropFileBytes) {
            uint32_t w = 0u;
            uint32_t h = 0u;
            if (safeImageDecode(png_buf.data(), png_got, &w, &h, nullptr, 0u) != 0u &&
                w > 0u && h > 0u && w <= kMaxTexDim && h <= kMaxTexDim) {
                const uint64_t rgba_bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ull;
                if (rgba_bytes > 0ull && rgba_bytes <= kMaxTexRgbaBytes) {
                    rgba_buf.resize(static_cast<size_t>(rgba_bytes));
                    if (safeImageDecode(png_buf.data(), png_got, &w, &h,
                                        rgba_buf.data(), static_cast<uint32_t>(rgba_bytes)) != 0u) {
                        has_tex = true;
                        tex_w = w;
                        tex_h = h;
                    }
                }
            }
        }

        OsmMeshDesc desc = {};
        desc.positions = parsed.positions.data();
        desc.normals = parsed.normals.data();
        desc.uvs = parsed.uvs.data();
        desc.vertex_count = static_cast<uint32_t>(parsed.positions.size() / 3u);
        desc.indices = parsed.indices.data();
        desc.index_count = static_cast<uint32_t>(parsed.indices.size());
        desc.texture_rgba = has_tex ? rgba_buf.data() : nullptr;
        desc.texture_w = has_tex ? tex_w : 0u;
        desc.texture_h = has_tex ? tex_h : 0u;
        desc.emissive = 0.0f;
        desc.double_sided = 0u;
        desc.pack_id = pack_id.c_str();

        const uint32_t idx = static_cast<uint32_t>(spec.kind);
        if (idx < kPropCount) {
            m_meshes[idx] = safeMeshCreate(&desc);
        }
    }
}

void PropCache::shutdown() {
    for (uint32_t i = 0; i < kPropCount; ++i) {
        if (m_meshes[i] != 0u) {
            safeMeshFree(m_meshes[i]);
            m_meshes[i] = 0u;
        }
    }
}

OsmMesh PropCache::meshFor(PropKind kind) const {
    const uint32_t idx = static_cast<uint32_t>(kind);
    return (idx < kPropCount) ? m_meshes[idx] : 0u;
}

PropKind PropCache::propKindFor(PackageKind pkg, NpcRole role, NpcState state) {
    // Service droids use integrated manipulators and never hold crew hand-held props.
    if (role == NpcRole::ServiceDroid) {
        return PropKind::None;
    }

    // Sleep, Emergency, and defensive postures carry no hand-held prop.
    if (pkg == PackageKind::Emergency ||
        pkg == PackageKind::Sleep ||
        state == NpcState::Sleep ||
        state == NpcState::Brace ||
        state == NpcState::Cower) {
        return PropKind::None;
    }

    // Carry sub-task always holds a crate (even while moving).
    if (state == NpcState::Carry) {
        return PropKind::Crate;
    }

    // Commuting / running actors carry no prop (other than Carry above).
    if (state == NpcState::Walk || state == NpcState::Run) {
        return PropKind::None;
    }

    if (pkg == PackageKind::Meal || pkg == PackageKind::Leisure) {
        return PropKind::Mug;
    }

    if (pkg == PackageKind::Work) {
        if (state == NpcState::WorkKneel ||
            role == NpcRole::Engineer ||
            role == NpcRole::RepairTech ||
            role == NpcRole::HangarTech) {
            return PropKind::Wrench;
        }
        if (state == NpcState::WorkConsole ||
            state == NpcState::Idle ||
            state == NpcState::TalkGesture ||
            state == NpcState::TalkNod ||
            state == NpcState::Sit) {
            return PropKind::Datapad;
        }
        return PropKind::None;
    }

    if (pkg == PackageKind::PostEventRecovery) {
        if (state == NpcState::WorkKneel ||
            role == NpcRole::Engineer ||
            role == NpcRole::RepairTech ||
            role == NpcRole::HangarTech ||
            role == NpcRole::OutpostTech) {
            return PropKind::Wrench;
        }
        if (state == NpcState::WorkConsole) {
            return PropKind::Datapad;
        }
        if (state == NpcState::Sit ||
            state == NpcState::Eat ||
            state == NpcState::TalkGesture ||
            state == NpcState::TalkNod) {
            return PropKind::Mug;
        }
        return PropKind::None;
    }

    // Errand, Charging, DirectInteraction, FallbackIdle.
    if (state == NpcState::Eat) return PropKind::Mug;
    if (state == NpcState::WorkKneel) return PropKind::Wrench;
    if (state == NpcState::WorkConsole) return PropKind::Datapad;
    return PropKind::None;
}

} // namespace npc
