// SPDX-License-Identifier: MIT
// Unit and adversarial tests for WasmMod (Wasmtime Cranelift JIT sandbox, 256 MiB cap, epoch timeout, 103 API 1.3 host imports).
#include "check.h"
#include "core/binding.h"
#include "mods/host.h"
#include "mods/loader.h"
#include "mods/manifest.h"
#include "mods/wasm_mod.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace mods;

namespace {

// Minimal spec-valid WebAssembly binary builder so tests need no external toolchain.
class WasmBuilder
{
public:
    enum ValType : uint8_t {
        kI32 = 0x7F,
        kI64 = 0x7E,
        kF32 = 0x7D,
        kF64 = 0x7C,
        kVoid = 0x40,
    };

    struct FuncType
    {
        std::vector<uint8_t> params;
        std::vector<uint8_t> results;
    };

    struct Import
    {
        std::string module;
        std::string name;
        uint8_t kind = 0; // 0=func, 2=memory
        uint32_t typeIdx = 0;
        uint32_t memMin = 0;
        bool memHasMax = false;
        uint32_t memMax = 0;
    };

    struct FuncDef
    {
        uint32_t typeIdx = 0;
        std::vector<uint8_t> locals; // each entry = 1 local of that valtype
        std::vector<uint8_t> body;
    };

    struct Export
    {
        std::string name;
        uint8_t kind = 0; // 0=func, 2=memory
        uint32_t index = 0;
    };

    struct DataSeg
    {
        uint32_t offset = 0;
        std::vector<uint8_t> bytes;
    };

    uint32_t addType(std::vector<uint8_t> params, std::vector<uint8_t> results = {})
    {
        m_types.push_back({std::move(params), std::move(results)});
        return uint32_t(m_types.size() - 1);
    }

    uint32_t addFuncImport(const std::string& mod, const std::string& name, uint32_t typeIdx)
    {
        Import imp;
        imp.module = mod;
        imp.name = name;
        imp.kind = 0;
        imp.typeIdx = typeIdx;
        m_imports.push_back(std::move(imp));
        return m_importedFuncs++;
    }

    void addMemImport(const std::string& mod, const std::string& name, uint32_t minPages, bool hasMax = false, uint32_t maxPages = 0)
    {
        Import imp;
        imp.module = mod;
        imp.name = name;
        imp.kind = 2;
        imp.memMin = minPages;
        imp.memHasMax = hasMax;
        imp.memMax = maxPages;
        m_imports.push_back(std::move(imp));
    }

    uint32_t addFunc(uint32_t typeIdx, std::vector<uint8_t> body, std::vector<uint8_t> locals = {})
    {
        const uint32_t idx = m_importedFuncs + uint32_t(m_funcs.size());
        m_funcs.push_back({typeIdx, std::move(locals), std::move(body)});
        return idx;
    }

    void setMemory(uint32_t minPages, bool hasMax = false, uint32_t maxPages = 0)
    {
        m_hasMem = true;
        m_memMin = minPages;
        m_memHasMax = hasMax;
        m_memMax = maxPages;
    }

    void addExport(const std::string& name, uint8_t kind, uint32_t index)
    {
        m_exports.push_back({name, kind, index});
    }

    void setStartFunc(uint32_t funcIdx)
    {
        m_hasStart = true;
        m_startFuncIdx = funcIdx;
    }

    void addData(uint32_t offset, const void* data, size_t len)
    {
        DataSeg seg;
        seg.offset = offset;
        const auto* p = static_cast<const uint8_t*>(data);
        seg.bytes.assign(p, p + len);
        m_data.push_back(std::move(seg));
    }

    void addDataBytes(uint32_t offset, std::vector<uint8_t> bytes)
    {
        m_data.push_back({offset, std::move(bytes)});
    }

    // Adds no-op required exports (except any listed in skip) and memory if requested.
    void addRequiredStubs(bool exportMemory = true, bool exportScratch = true, uint32_t scratchAddr = 0x2000, uint32_t scratchCap = 0x1000)
    {
        if (exportMemory) {
            if (!m_hasMem)
                setMemory(1);
            addExport("memory", 2, 0);
        }
        const uint32_t tVoid = addType({});
        const uint32_t tI32Ret = addType({}, {kI32});
        const uint32_t tI32I32 = addType({kI32}, {kI32});
        const uint32_t tII = addType({kI32, kI32});
        const uint32_t tI = addType({kI32});
        const uint32_t tIF = addType({kI32, kF64});

        const uint32_t fInit = addFunc(tVoid, {});
        addExport("_initialize", 0, fInit);

        if (exportScratch) {
            std::vector<uint8_t> body;
            // if (arg0 <= scratchCap) return scratchAddr; else return 0;
            opLocalGet(body, 0);
            opI32Const(body, int32_t(scratchCap));
            body.push_back(0x4D); // i32.le_u
            body.push_back(0x04); body.push_back(kI32); // if (result i32)
            opI32Const(body, int32_t(scratchAddr));
            body.push_back(0x05); // else
            opI32Const(body, 0);
            body.push_back(0x0B); // end
            const uint32_t fScratch = addFunc(tI32I32, std::move(body));
            addExport("osm_mod_scratch", 0, fScratch);
        }

        std::vector<uint8_t> startBody;
        opI32Const(startBody, 1);
        const uint32_t fStart = addFunc(tI32Ret, std::move(startBody));
        addExport("osm_mod_start", 0, fStart);

        addExport("osm_mod_stop", 0, addFunc(tVoid, {}));
        addExport("osm_display_open", 0, addFunc(tII, {}));
        addExport("osm_display_close", 0, addFunc(tI, {}));
        addExport("osm_display_draw", 0, addFunc(tIF, {}));
        addExport("osm_event", 0, addFunc(tII, {}));
    }

    QByteArray build() const
    {
        std::vector<uint8_t> out = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

        if (!m_types.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_types.size()));
            for (const auto& t : m_types) {
                sec.push_back(0x60);
                putU32(sec, uint32_t(t.params.size()));
                sec.insert(sec.end(), t.params.begin(), t.params.end());
                putU32(sec, uint32_t(t.results.size()));
                sec.insert(sec.end(), t.results.begin(), t.results.end());
            }
            putSection(out, 1, sec);
        }

        if (!m_imports.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_imports.size()));
            for (const auto& imp : m_imports) {
                putStr(sec, imp.module);
                putStr(sec, imp.name);
                sec.push_back(imp.kind);
                if (imp.kind == 0) {
                    putU32(sec, imp.typeIdx);
                } else if (imp.kind == 2) {
                    sec.push_back(imp.memHasMax ? 0x01 : 0x00);
                    putU32(sec, imp.memMin);
                    if (imp.memHasMax)
                        putU32(sec, imp.memMax);
                }
            }
            putSection(out, 2, sec);
        }

        if (!m_funcs.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_funcs.size()));
            for (const auto& f : m_funcs)
                putU32(sec, f.typeIdx);
            putSection(out, 3, sec);
        }

        if (m_hasMem) {
            std::vector<uint8_t> sec;
            putU32(sec, 1);
            sec.push_back(m_memHasMax ? 0x01 : 0x00);
            putU32(sec, m_memMin);
            if (m_memHasMax)
                putU32(sec, m_memMax);
            putSection(out, 5, sec);
        }

        if (!m_exports.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_exports.size()));
            for (const auto& e : m_exports) {
                putStr(sec, e.name);
                sec.push_back(e.kind);
                putU32(sec, e.index);
            }
            putSection(out, 7, sec);
        }

        if (m_hasStart) {
            std::vector<uint8_t> sec;
            putU32(sec, m_startFuncIdx);
            putSection(out, 8, sec);
        }

        if (!m_funcs.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_funcs.size()));
            for (const auto& f : m_funcs) {
                std::vector<uint8_t> entry;
                putU32(entry, uint32_t(f.locals.size()));
                for (uint8_t vt : f.locals) {
                    putU32(entry, 1);
                    entry.push_back(vt);
                }
                entry.insert(entry.end(), f.body.begin(), f.body.end());
                entry.push_back(0x0B); // end
                putU32(sec, uint32_t(entry.size()));
                sec.insert(sec.end(), entry.begin(), entry.end());
            }
            putSection(out, 10, sec);
        }

        if (!m_data.empty()) {
            std::vector<uint8_t> sec;
            putU32(sec, uint32_t(m_data.size()));
            for (const auto& d : m_data) {
                sec.push_back(0x00); // active, memory 0
                opI32Const(sec, int32_t(d.offset));
                sec.push_back(0x0B); // end expr
                putU32(sec, uint32_t(d.bytes.size()));
                sec.insert(sec.end(), d.bytes.begin(), d.bytes.end());
            }
            putSection(out, 11, sec);
        }

        return QByteArray(reinterpret_cast<const char*>(out.data()), int(out.size()));
    }

    static void putU32(std::vector<uint8_t>& dst, uint32_t v)
    {
        do {
            uint8_t b = uint8_t(v & 0x7Fu);
            v >>= 7;
            if (v)
                b |= 0x80u;
            dst.push_back(b);
        } while (v);
    }

    static void putI32(std::vector<uint8_t>& dst, int32_t v)
    {
        bool more = true;
        while (more) {
            uint8_t b = uint8_t(v & 0x7F);
            v >>= 7;
            const bool signBit = (b & 0x40) != 0;
            if ((v == 0 && !signBit) || (v == -1 && signBit))
                more = false;
            else
                b |= 0x80u;
            dst.push_back(b);
        }
    }

    static void opI32Const(std::vector<uint8_t>& dst, int32_t v)
    {
        dst.push_back(0x41);
        putI32(dst, v);
    }

    static void opF32Const(std::vector<uint8_t>& dst, float v)
    {
        dst.push_back(0x43);
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        dst.insert(dst.end(), p, p + 4);
    }

    static void opLocalGet(std::vector<uint8_t>& dst, uint32_t idx)
    {
        dst.push_back(0x20);
        putU32(dst, idx);
    }

    static void opLocalSet(std::vector<uint8_t>& dst, uint32_t idx)
    {
        dst.push_back(0x21);
        putU32(dst, idx);
    }

    static void opCall(std::vector<uint8_t>& dst, uint32_t fnIdx)
    {
        dst.push_back(0x10);
        putU32(dst, fnIdx);
    }

    static void opI32Store(std::vector<uint8_t>& dst, uint32_t align, uint32_t offset)
    {
        dst.push_back(0x36);
        putU32(dst, align);
        putU32(dst, offset);
    }

    static void opI32Store8(std::vector<uint8_t>& dst, uint32_t offset)
    {
        dst.push_back(0x3A);
        putU32(dst, 0);
        putU32(dst, offset);
    }

    static void opI32Load(std::vector<uint8_t>& dst, uint32_t align, uint32_t offset)
    {
        dst.push_back(0x28);
        putU32(dst, align);
        putU32(dst, offset);
    }

    static void opDrop(std::vector<uint8_t>& dst) { dst.push_back(0x1A); }

    static void opMemGrow(std::vector<uint8_t>& dst)
    {
        dst.push_back(0x40);
        dst.push_back(0x00);
    }

    static void opMemSize(std::vector<uint8_t>& dst)
    {
        dst.push_back(0x3F);
        dst.push_back(0x00);
    }

private:
    static void putStr(std::vector<uint8_t>& dst, const std::string& s)
    {
        putU32(dst, uint32_t(s.size()));
        dst.insert(dst.end(), s.begin(), s.end());
    }

    static void putSection(std::vector<uint8_t>& dst, uint8_t id, const std::vector<uint8_t>& body)
    {
        dst.push_back(id);
        putU32(dst, uint32_t(body.size()));
        dst.insert(dst.end(), body.begin(), body.end());
    }

    std::vector<FuncType> m_types;
    std::vector<Import> m_imports;
    std::vector<FuncDef> m_funcs;
    std::vector<Export> m_exports;
    std::vector<DataSeg> m_data;
    uint32_t m_importedFuncs = 0;
    bool m_hasMem = false;
    uint32_t m_memMin = 0;
    bool m_memHasMax = false;
    uint32_t m_memMax = 0;
    bool m_hasStart = false;
    uint32_t m_startFuncIdx = 0;
};

struct MockHostState
{
    QStringList logs;
    int shipStateCalls = 0;
    int lightSetCalls = 0;
    int systemsCalls = 0;
    int pixelsCalls = 0;
    int storeSetCalls = 0;
    OsmLight lastLight = {};
    int meshCreateCalls = 0;
    std::vector<float> lastPositions;
    std::vector<float> lastNormals;
    std::vector<float> lastUvs;
    std::vector<uint32_t> lastIndices;
    std::vector<uint8_t> lastTex;
    uint32_t lastTexW = 0;
    uint32_t lastTexH = 0;
    float lastEmissive = 0.f;
    uint32_t lastDoubleSided = 0;
    QString lastPackId;
    uint16_t lastHiddenPart = 0;
    uint32_t lastHiddenVal = 0;
    uint16_t lastMeshOfPart = 0;
    int memGrowResult1 = 99;
    int memGrowResult2 = 99;
    int memSizeAfter = 0;
};

OsmHost makeMockHost(MockHostState* s)
{
    OsmHost h = {};
    h.size = sizeof(OsmHost);
    h.version = OSM_API_VERSION;
    h.self = s;
    h.log = [](void* self, const char* text) {
        static_cast<MockHostState*>(self)->logs.append(QString::fromUtf8(text ? text : ""));
    };
    h.ship_state = [](void* self, OsmShip, OsmShipState* out) -> int {
        auto* st = static_cast<MockHostState*>(self);
        st->shipStateCalls++;
        if (!out || out->size < sizeof(uint32_t))
            return 0;
        const uint32_t copySize = std::min<uint32_t>(out->size, uint32_t(sizeof(OsmShipState)));
        OsmShipState filled = {};
        filled.size = copySize;
        filled.has = OSM_HAS_ALERT | OSM_HAS_FUEL;
        filled.alert = OSM_YELLOW;
        filled.fuel = 0.75f;
        std::memcpy(out, &filled, copySize);
        return 1;
    };
    h.light_set = [](void* self, OsmShip, uint32_t, const OsmLight* light) {
        auto* st = static_cast<MockHostState*>(self);
        st->lightSetCalls++;
        if (light)
            st->lastLight = *light;
    };
    h.part_hide = [](void* self, OsmShip, uint16_t partId, uint32_t hidden) {
        auto* st = static_cast<MockHostState*>(self);
        st->lastHiddenPart = partId;
        st->lastHiddenVal = hidden;
    };
    h.part_mesh_of = [](void* self, OsmShip, uint16_t partId) -> OsmMesh {
        auto* st = static_cast<MockHostState*>(self);
        st->lastMeshOfPart = partId;
        return OsmMesh(0x1000u + partId);
    };
    h.mesh_create = [](void* self, const OsmMeshDesc* desc) -> OsmMesh {
        auto* st = static_cast<MockHostState*>(self);
        st->meshCreateCalls++;
        if (!desc || !desc->positions || !desc->indices)
            return 0;
        st->lastPositions.assign(desc->positions, desc->positions + size_t(desc->vertex_count) * 3);
        if (desc->normals)
            st->lastNormals.assign(desc->normals, desc->normals + size_t(desc->vertex_count) * 3);
        else
            st->lastNormals.clear();
        if (desc->uvs)
            st->lastUvs.assign(desc->uvs, desc->uvs + size_t(desc->vertex_count) * 2);
        else
            st->lastUvs.clear();
        st->lastIndices.assign(desc->indices, desc->indices + size_t(desc->index_count));
        if (desc->texture_rgba && desc->texture_w && desc->texture_h) {
            const size_t n = size_t(desc->texture_w) * size_t(desc->texture_h) * 4;
            st->lastTex.assign(desc->texture_rgba, desc->texture_rgba + n);
            st->lastTexW = desc->texture_w;
            st->lastTexH = desc->texture_h;
        } else {
            st->lastTex.clear();
            st->lastTexW = 0;
            st->lastTexH = 0;
        }
        st->lastEmissive = desc->emissive;
        st->lastDoubleSided = desc->double_sided;
        st->lastPackId = desc->pack_id ? QString::fromUtf8(desc->pack_id) : QString();
        return 77u;
    };
    return h;
}

void putLeU32(std::vector<uint8_t>& buf, size_t off, uint32_t v)
{
    std::memcpy(buf.data() + off, &v, 4);
}

void putLeF32(std::vector<uint8_t>& buf, size_t off, float v)
{
    std::memcpy(buf.data() + off, &v, 4);
}

} // namespace

TEST(wasm_rejects_non_osm_import)
{
    WasmBuilder b;
    const uint32_t t = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    b.addFuncImport("wasi_snapshot_preview1", "fd_write", t);
    b.addRequiredStubs();

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(!mod);
    CHECK(!err.isEmpty());
}

TEST(wasm_rejects_missing_required_export)
{
    MockHostState state;
    const OsmHost host = makeMockHost(&state);

    {
        WasmBuilder b;
        b.addRequiredStubs(true, false); // missing osm_mod_scratch
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("osm_mod_scratch")));
    }
    {
        WasmBuilder b;
        b.setMemory(1);
        b.addRequiredStubs(false, true); // missing exported memory
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("memory")));
    }
}

TEST(wasm_enforces_256mib_memory_cap)
{
    MockHostState state;
    const OsmHost host = makeMockHost(&state);

    // 1. Module declaring initial 4097 pages (> 256 MiB) must be rejected at load.
    {
        WasmBuilder b;
        b.setMemory(4097);
        b.addRequiredStubs();
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("exceeds 256 MiB")));
    }

    // 2. Module declaring initial 1 page (max 5000) calling memory.grow(4096) must get -1 without OOM.
    {
        WasmBuilder strict;
        strict.setMemory(1, true, 5000);
        const uint32_t sVoid = strict.addType({});
        const uint32_t sI32Ret = strict.addType({}, {WasmBuilder::kI32});
        const uint32_t sI32I32 = strict.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
        const uint32_t sII = strict.addType({WasmBuilder::kI32, WasmBuilder::kI32});
        const uint32_t sI = strict.addType({WasmBuilder::kI32});
        const uint32_t sIF = strict.addType({WasmBuilder::kI32, WasmBuilder::kF64});
        strict.addExport("memory", 2, 0);
        strict.addExport("_initialize", 0, strict.addFunc(sVoid, {}));
        std::vector<uint8_t> sc;
        WasmBuilder::opI32Const(sc, 0x2000);
        strict.addExport("osm_mod_scratch", 0, strict.addFunc(sI32I32, std::move(sc)));

        std::vector<uint8_t> sb;
        // grow(4096) == -1
        WasmBuilder::opI32Const(sb, 4096);
        WasmBuilder::opMemGrow(sb);
        WasmBuilder::opI32Const(sb, -1);
        sb.push_back(0x46); // i32.eq
        // size() == 1
        WasmBuilder::opMemSize(sb);
        WasmBuilder::opI32Const(sb, 1);
        sb.push_back(0x46); // i32.eq
        sb.push_back(0x71); // i32.and
        // grow(1) == 1
        WasmBuilder::opI32Const(sb, 1);
        WasmBuilder::opMemGrow(sb);
        WasmBuilder::opI32Const(sb, 1);
        sb.push_back(0x46); // i32.eq
        sb.push_back(0x71); // i32.and
        // size() == 2
        WasmBuilder::opMemSize(sb);
        WasmBuilder::opI32Const(sb, 2);
        sb.push_back(0x46); // i32.eq
        sb.push_back(0x71); // i32.and
        strict.addExport("osm_mod_start", 0, strict.addFunc(sI32Ret, std::move(sb)));

        strict.addExport("osm_mod_stop", 0, strict.addFunc(sVoid, {}));
        strict.addExport("osm_display_open", 0, strict.addFunc(sII, {}));
        strict.addExport("osm_display_close", 0, strict.addFunc(sI, {}));
        strict.addExport("osm_display_draw", 0, strict.addFunc(sIF, {}));
        strict.addExport("osm_event", 0, strict.addFunc(sII, {}));

        QString err;
        auto mod = WasmMod::load(strict.build(), &host, &err);
        CHECK(mod != nullptr);
        if (mod) {
            CHECK(mod->start(&err));
            CHECK(QString::fromLatin1(mod->engineMode()) == QStringLiteral("cranelift-jit"));
            mod->stop();
        }
    }
}

TEST(wasm_bounds_check_rejects_oob_and_wraparound)
{
    WasmBuilder b;
    const uint32_t tLog = b.addType({WasmBuilder::kI32});
    const uint32_t tShipState = b.addType({WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tPanelPixels = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tSystems = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tStoreSet = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});

    const uint32_t impLog = b.addFuncImport("osm", "osm_log", tLog);
    const uint32_t impShipState = b.addFuncImport("osm", "osm_ship_state", tShipState);
    const uint32_t impPixels = b.addFuncImport("osm", "osm_panel_pixels", tPanelPixels);
    const uint32_t impSystems = b.addFuncImport("osm", "osm_systems", tSystems);
    const uint32_t impStoreSet = b.addFuncImport("osm", "osm_store_set", tStoreSet);

    b.setMemory(1);
    b.addData(0x100, "k", 2);
    b.addExport("memory", 2, 0);

    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    // Write valid size=600 at 0xFFFC (4 bytes fit, 600 bytes overflow 64 KiB page) to catch naive checks.
    std::vector<uint8_t> start;
    // Wraparound/OOB osm_log(0xfffffff0)
    WasmBuilder::opI32Const(start, int32_t(0xfffffff0u));
    WasmBuilder::opCall(start, impLog);
    // Wraparound osm_store_set("k", 0xfffffff0, 32) -> must return 0
    WasmBuilder::opI32Const(start, 0x100);
    WasmBuilder::opI32Const(start, int32_t(0xfffffff0u));
    WasmBuilder::opI32Const(start, 32);
    WasmBuilder::opCall(start, impStoreSet);
    WasmBuilder::opDrop(start);
    // OOB osm_ship_state(1, 0xFFFC) with size=600 -> must return 0 without calling host
    WasmBuilder::opI32Const(start, 0xFFFC);
    WasmBuilder::opI32Const(start, 600);
    WasmBuilder::opI32Store(start, 2, 0);
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, 0xFFFC);
    WasmBuilder::opCall(start, impShipState);
    WasmBuilder::opDrop(start);
    // OOB osm_ship_state(1, 0x10000) -> must return 0
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, 0x10000);
    WasmBuilder::opCall(start, impShipState);
    WasmBuilder::opDrop(start);
    // Overflowing stride*most in osm_systems(1, 0x200, 0x10001, 0x10001)
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, 0x200);
    WasmBuilder::opI32Const(start, 0x10001);
    WasmBuilder::opI32Const(start, 0x10001);
    WasmBuilder::opCall(start, impSystems);
    WasmBuilder::opDrop(start);
    // Overflowing w*h*4 in osm_panel_pixels(0x40000001, 4, 0x200)
    WasmBuilder::opI32Const(start, int32_t(0x40000001u));
    WasmBuilder::opI32Const(start, 4);
    WasmBuilder::opI32Const(start, 0x200);
    WasmBuilder::opCall(start, impPixels);

    WasmBuilder::opI32Const(start, 1);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(start)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.systems = [](void* self, OsmShip, OsmSystem*, uint32_t, uint32_t) -> uint32_t {
        static_cast<MockHostState*>(self)->systemsCalls++;
        return 0u;
    };
    host.panel_pixels = [](void* self, uint32_t, uint32_t, const uint8_t*) {
        static_cast<MockHostState*>(self)->pixelsCalls++;
    };
    host.store_set = [](void* self, const char*, const uint8_t*, uint32_t) -> uint32_t {
        static_cast<MockHostState*>(self)->storeSetCalls++;
        return 1u;
    };

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(state.logs.size() == 1 && state.logs[0].contains(QStringLiteral("2,048")));
        CHECK(state.shipStateCalls == 0);
        CHECK(state.systemsCalls == 0);
        CHECK(state.pixelsCalls == 0);
        CHECK(state.storeSetCalls == 0);
        mod->stop();
    }
}

TEST(wasm_unterminated_string_at_end_of_memory)
{
    WasmBuilder b;
    const uint32_t tLog = b.addType({WasmBuilder::kI32});
    const uint32_t impLog = b.addFuncImport("osm", "osm_log", tLog);
    b.setMemory(1); // 65536 bytes
    // Place 16 non-NUL 'A' bytes right at the very end [65520 .. 65535].
    b.addDataBytes(65520, std::vector<uint8_t>(16, uint8_t('A')));
    b.addExport("memory", 2, 0);

    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> start;
    WasmBuilder::opI32Const(start, 65520);
    WasmBuilder::opCall(start, impLog);
    WasmBuilder::opI32Const(start, 1);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(start)));

    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(state.logs.size() == 1);
        if (state.logs.size() == 1)
            CHECK(state.logs[0] == QString(16, QLatin1Char('A')));
        mod->stop();
    }
}

TEST(wasm_unaligned_struct_pointer_safe)
{
    WasmBuilder b;
    const uint32_t tShipState = b.addType({WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tLightSet = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t impShipState = b.addFuncImport("osm", "osm_ship_state", tShipState);
    const uint32_t impLightSet = b.addFuncImport("osm", "osm_light_set", tLightSet);

    b.setMemory(1);
    // Place OsmShipState at odd address 0x1001 with size = sizeof(OsmShipState).
    std::vector<uint8_t> shipBytes(sizeof(OsmShipState), 0);
    putLeU32(shipBytes, 0, uint32_t(sizeof(OsmShipState)));
    b.addDataBytes(0x1001, std::move(shipBytes));

    // Place OsmLight at odd address 0x2001.
    std::vector<uint8_t> lightBytes(sizeof(OsmLight), 0);
    putLeF32(lightBytes, 0, 1.5f);   // at[0]
    putLeF32(lightBytes, 24, 2.25f); // rgb[0]
    putLeF32(lightBytes, 36, 40.f);  // range_ft
    putLeU32(lightBytes, 48, 1u);    // aboard_only
    b.addDataBytes(0x2001, std::move(lightBytes));

    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x3000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> start;
    // Call osm_light_set(1, 3, 0x2001)
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, 3);
    WasmBuilder::opI32Const(start, 0x2001);
    WasmBuilder::opCall(start, impLightSet);
    // Call osm_ship_state(1, 0x1001) and check returned alert field at 0x1001 + 8 == OSM_YELLOW
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, 0x1001);
    WasmBuilder::opCall(start, impShipState);
    // check ret == 1 && *(u32*)(0x1001 + 8) == OSM_YELLOW
    WasmBuilder::opI32Const(start, 1);
    start.push_back(0x46); // i32.eq
    WasmBuilder::opI32Const(start, 0x1001);
    WasmBuilder::opI32Load(start, 0, 8);
    WasmBuilder::opI32Const(start, int32_t(OSM_YELLOW));
    start.push_back(0x46); // i32.eq
    start.push_back(0x71); // i32.and
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(start)));

    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(state.shipStateCalls == 1);
        CHECK(state.lightSetCalls == 1);
        CHECK(std::fabs(state.lastLight.at[0] - 1.5f) < 1e-6f);
        CHECK(std::fabs(state.lastLight.rgb[0] - 2.25f) < 1e-6f);
        CHECK(std::fabs(state.lastLight.range_ft - 40.f) < 1e-6f);
        CHECK(state.lastLight.aboard_only == 1u);
        mod->stop();
    }
}

TEST(wasm_mesh_desc_48_to_80_unmarshal_and_oob_reject)
{
    WasmBuilder b;
    const uint32_t tMeshCreate = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impMeshCreate = b.addFuncImport("osm", "osm_mesh_create", tMeshCreate);
    const uint32_t tHide = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t impHide = b.addFuncImport("osm", "osm_part_hide", tHide);
    const uint32_t tMeshOf = b.addType({WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impMeshOf = b.addFuncImport("osm", "osm_part_mesh_of", tMeshOf);

    b.setMemory(1);

    // Valid geometry at odd offsets to prove alignment-safe copies too.
    constexpr uint32_t kPos = 0x1001;
    constexpr uint32_t kNorm = 0x1101;
    constexpr uint32_t kUv = 0x1201;
    constexpr uint32_t kIdx = 0x1301;
    constexpr uint32_t kTex = 0x1401;
    constexpr uint32_t kPack = 0x1501;
    constexpr uint32_t kValidDesc = 0x2001;
    constexpr uint32_t kOobPosDesc = 0x2100;
    constexpr uint32_t kOverflowTexDesc = 0x2200;

    std::vector<uint8_t> pos(36, 0);
    putLeF32(pos, 0, 1.f); putLeF32(pos, 12, 2.f); putLeF32(pos, 28, 3.f);
    b.addDataBytes(kPos, pos);

    std::vector<uint8_t> norm(36, 0);
    putLeF32(norm, 8, 1.f); putLeF32(norm, 20, 1.f); putLeF32(norm, 32, 1.f);
    b.addDataBytes(kNorm, norm);

    std::vector<uint8_t> uv(24, 0);
    putLeF32(uv, 8, 1.f); putLeF32(uv, 20, 1.f);
    b.addDataBytes(kUv, uv);

    std::vector<uint8_t> idx(12, 0);
    putLeU32(idx, 0, 0); putLeU32(idx, 4, 1); putLeU32(idx, 8, 2);
    b.addDataBytes(kIdx, idx);

    std::vector<uint8_t> tex(16, 0xAB); // 2x2 RGBA8
    tex[0] = 0x11; tex[15] = 0x99;
    b.addDataBytes(kTex, tex);

    b.addData(kPack, "test-pack", 10);

    // 48-byte wasm32 OsmMeshDesc (valid)
    std::vector<uint8_t> valid(48, 0);
    putLeU32(valid, 0, kPos);
    putLeU32(valid, 4, kNorm);
    putLeU32(valid, 8, kUv);
    putLeU32(valid, 12, 3);
    putLeU32(valid, 16, kIdx);
    putLeU32(valid, 20, 3);
    putLeU32(valid, 24, kTex);
    putLeU32(valid, 28, 2);
    putLeU32(valid, 32, 2);
    putLeF32(valid, 36, 1.25f);
    putLeU32(valid, 40, 1u);
    putLeU32(valid, 44, kPack);
    b.addDataBytes(kValidDesc, valid);

    // Invalid: OOB nested positions pointer
    std::vector<uint8_t> oobPos = valid;
    putLeU32(oobPos, 0, 0xFFFFF000u);
    b.addDataBytes(kOobPosDesc, oobPos);

    // Invalid: overflowing texture_w * texture_h * 4
    std::vector<uint8_t> ovTex = valid;
    putLeU32(ovTex, 28, 0x40000001u);
    putLeU32(ovTex, 32, 4u);
    b.addDataBytes(kOverflowTexDesc, ovTex);

    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x3000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> start;
    // part_hide / part_mesh_of narrow uint16_t masking check
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, int32_t(0x12340056u));
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opCall(start, impHide);
    WasmBuilder::opI32Const(start, 1);
    WasmBuilder::opI32Const(start, int32_t(0xABCD0078u));
    WasmBuilder::opCall(start, impMeshOf);
    WasmBuilder::opI32Const(start, int32_t(0x1078u));
    start.push_back(0x46); // i32.eq

    // valid mesh_create -> 77
    WasmBuilder::opI32Const(start, int32_t(kValidDesc));
    WasmBuilder::opCall(start, impMeshCreate);
    WasmBuilder::opI32Const(start, 77);
    start.push_back(0x46);
    start.push_back(0x71);

    // oob pos -> 0
    WasmBuilder::opI32Const(start, int32_t(kOobPosDesc));
    WasmBuilder::opCall(start, impMeshCreate);
    WasmBuilder::opI32Const(start, 0);
    start.push_back(0x46);
    start.push_back(0x71);

    // overflowing tex -> 0
    WasmBuilder::opI32Const(start, int32_t(kOverflowTexDesc));
    WasmBuilder::opCall(start, impMeshCreate);
    WasmBuilder::opI32Const(start, 0);
    start.push_back(0x46);
    start.push_back(0x71);

    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(start)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(state.meshCreateCalls == 1);
        CHECK(state.lastPositions.size() == 9);
        CHECK(state.lastNormals.size() == 9);
        CHECK(state.lastUvs.size() == 6);
        CHECK(state.lastIndices.size() == 3);
        if (state.lastPositions.size() == 9) {
            CHECK(std::fabs(state.lastPositions[0] - 1.f) < 1e-6f);
            CHECK(std::fabs(state.lastPositions[3] - 2.f) < 1e-6f);
            CHECK(std::fabs(state.lastPositions[7] - 3.f) < 1e-6f);
        }
        CHECK(state.lastTexW == 2u && state.lastTexH == 2u && state.lastTex.size() == 16);
        if (state.lastTex.size() == 16)
            CHECK(state.lastTex[0] == 0x11 && state.lastTex[15] == 0x99);
        CHECK(std::fabs(state.lastEmissive - 1.25f) < 1e-6f);
        CHECK(state.lastDoubleSided == 1u);
        CHECK(state.lastPackId == QStringLiteral("test-pack"));
        CHECK(state.lastHiddenPart == 0x0056u && state.lastHiddenVal == 1u);
        CHECK(state.lastMeshOfPart == 0x0078u);
        mod->stop();
    }
}

TEST(wasm_watchdog_kills_infinite_loop)
{
    WasmBuilder b;
    b.setMemory(1);
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));
    std::vector<uint8_t> st;
    WasmBuilder::opI32Const(st, 1);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(st)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));

    // loop { br 0 }
    std::vector<uint8_t> infLoop = {
        0x03, 0x40, // loop void
        0x0C, 0x00, // br 0
        0x0B,       // end loop
    };
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, std::move(infLoop)));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        QElapsedTimer timer;
        timer.start();
        const bool ok = mod->displayDraw(1u, 0.5, &err);
        const qint64 ms = timer.elapsed();
        std::printf("  [watchdog] infinite loop terminated in %lld ms: %s\n", static_cast<long long>(ms), err.toUtf8().constData());
        CHECK(!ok);
        CHECK(err.contains(QStringLiteral("time"), Qt::CaseInsensitive));
        CHECK(ms >= 900 && ms < 3000);
        mod->stop();
    }

    // Subsequent loads and calls must continue working cleanly.
    WasmBuilder clean;
    clean.addRequiredStubs();
    auto mod2 = WasmMod::load(clean.build(), &host, &err);
    CHECK(mod2 != nullptr);
    if (mod2) {
        CHECK(mod2->start(&err));
        CHECK(mod2->displayDraw(1u, 1.0, &err));
        OsmDisplayInfo info = {};
        info.size = sizeof(info);
        info.ship = 1;
        CHECK(mod2->displayOpen(1u, &info, &err));
        OsmEvent ev = {};
        ev.size = sizeof(ev);
        ev.kind = OSM_EVENT_ALERT;
        CHECK(mod2->event(1u, &ev, &err));
        CHECK(mod2->displayClose(1u, &err));
        CHECK(!mod2->hasShipDraw());
        CHECK(!mod2->hasWorldTick());
        CHECK(!mod2->hasBuildingDraw());
        mod2->stop();
    }
}

TEST(wasm_slow_host_call_does_not_trip_watchdog)
{
    WasmBuilder b;
    b.setMemory(1);
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    const uint32_t fLog = b.addFuncImport("osm", "osm_log", tI);
    b.addData(0x100, "slow-host\0", 10);

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));
    std::vector<uint8_t> st;
    WasmBuilder::opI32Const(st, 1);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(st)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));

    // Call osm_log twice; the first call sleeps longer than kCallTimeoutMs inside the host.
    std::vector<uint8_t> draw;
    WasmBuilder::opI32Const(draw, 0x100);
    WasmBuilder::opCall(draw, fLog);
    WasmBuilder::opI32Const(draw, 0x100);
    WasmBuilder::opCall(draw, fLog);
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, std::move(draw)));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    struct SlowState {
        int calls = 0;
    } slow;
    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.self = &slow;
    host.log = [](void* self, const char*) {
        auto* s = static_cast<SlowState*>(self);
        if (s->calls++ == 0)
            QThread::msleep(static_cast<unsigned long>(WasmMod::kCallTimeoutMs + 300));
    };

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(mod->displayDraw(1u, 0.5, &err));
        CHECK(slow.calls == 2);
        // Subsequent call must still succeed without being marked faulted.
        CHECK(mod->displayDraw(1u, 1.0, &err));
        CHECK(slow.calls == 4);
        mod->stop();
    }
}

TEST(wasm_all_103_imports_registered)
{
    WasmBuilder b;
    const auto i = WasmBuilder::kI32;
    const auto f = WasmBuilder::kF32;

    auto add = [&](const char* name, std::vector<uint8_t> params, std::vector<uint8_t> results = {}) {
        const uint32_t t = b.addType(std::move(params), std::move(results));
        b.addFuncImport("osm", name, t);
    };

    // API 1.0 (25)
    add("osm_log", {i});
    add("osm_aboard", {i}, {i});
    add("osm_viewer", {i, i}, {i});
    add("osm_ship_state", {i, i}, {i});
    add("osm_systems", {i, i, i, i}, {i});
    add("osm_stations", {i, i, i, i}, {i});
    add("osm_contacts", {i, i, i, i}, {i});
    add("osm_contacts_source", {i}, {i});
    add("osm_ship_triangles", {i, i, i, i}, {i});
    add("osm_option", {i, i, i}, {i});
    add("osm_pace", {i, i});
    add("osm_panel_begin", {i, i});
    add("osm_panel_rect", {f, f, f, f, f, i});
    add("osm_panel_line", {f, f, f, f, f, i});
    add("osm_panel_shape", {i, i, i});
    add("osm_panel_text", {f, f, f, i, i, i});
    add("osm_panel_pixels", {i, i, i});
    add("osm_panel_end", {});
    add("osm_scene_begin", {i});
    add("osm_scene_lines", {i, i, f, i});
    add("osm_scene_points", {i, i, f, i});
    add("osm_scene_mesh", {i, i, i, i, i});
    add("osm_scene_text", {f, f, f, f, i, i, i});
    add("osm_scene_panel", {i, i, i});
    add("osm_scene_end", {});

    // API 1.1 (26)
    add("osm_ship_pace", {i, i});
    add("osm_sound_load", {i, i, i}, {i});
    add("osm_sound_play", {i, i, i, f, f, i}, {i});
    add("osm_sound_stop", {i});
    add("osm_sound_set", {i, f, f});
    add("osm_sound_free", {i});
    add("osm_audio_mute_stock_alert", {i, i});
    add("osm_particles_emit", {i, i, i});
    add("osm_ship_scene_begin", {i});
    add("osm_ship_scene_lines", {i, i, f, i});
    add("osm_ship_scene_points", {i, i, f, i});
    add("osm_ship_scene_mesh", {i, i, i, i, i});
    add("osm_ship_scene_text", {f, f, f, f, i, i, i});
    add("osm_ship_scene_end", {});
    add("osm_light_set", {i, i, i});
    add("osm_light_clear", {i, i});
    add("osm_room_light_scale", {i, i, f, f, f});
    add("osm_parts_tagged", {i, i, i, i, i}, {i});
    add("osm_part_hide", {i, i, i});
    add("osm_part_mesh_of", {i, i}, {i});
    add("osm_mesh_create", {i}, {i});
    add("osm_mesh_free", {i});
    add("osm_draw_mesh", {i, i, i, i, f});
    add("osm_pack_list", {i, i, i, i}, {i});
    add("osm_pack_file", {i, i, i, i}, {i});
    add("osm_image_decode", {i, i, i, i, i, i}, {i});

    // API 1.2 (18)
    add("osm_rooms", {i, i, i, i}, {i});
    add("osm_repair_needs", {i, i, i, i}, {i});
    add("osm_shots", {i, i, i, i}, {i});
    add("osm_weapons", {i, i, i, i}, {i});
    add("osm_where", {i}, {i});
    add("osm_map_version", {}, {i});
    add("osm_map_stars", {i, i, i}, {i});
    add("osm_map_lanes", {i, i, i}, {i});
    add("osm_map_route", {i, i, i}, {i});
    add("osm_map_here", {i, i, i}, {i});
    add("osm_map_galaxy", {i, i, i, i, i, i}, {i});
    add("osm_files", {i, i, i, i}, {i});
    add("osm_file_read", {i, i, i, i, i}, {i});
    add("osm_music_play", {i, i, f, f, i}, {i});
    add("osm_music_stop", {f});
    add("osm_panel_view", {i, i}, {i});
    add("osm_ship_aboard", {i}, {i});
    add("osm_sound_playing", {i}, {i});

    // API 1.3 (34)
    add("osm_archetype_from_species", {i}, {i});
    add("osm_archetype_ready", {i}, {i});
    add("osm_archetype_free", {i});
    add("osm_clip_load", {i, i}, {i});
    add("osm_actors_submit", {i, i, i, i, i}, {i});
    add("osm_ship_walk_rooms", {i, i, i, i}, {i});
    add("osm_ship_walk_edges", {i, i, i, i}, {i});
    add("osm_ship_walk_spots", {i, i, i, i}, {i});
    add("osm_ship_floor_sample", {i, i, i, i}, {i});
    add("osm_ship_roster", {i, i, i, i}, {i});
    add("osm_empire_person_name", {i, i, i, i, i}, {i});
    add("osm_city_info", {i}, {i});
    add("osm_city_buildings", {i, i, i}, {i});
    add("osm_world_roads", {i, i, i}, {i});
    add("osm_city_fences", {i, i, i}, {i});
    add("osm_building_walk_rooms", {i, i, i, i}, {i});
    add("osm_building_walk_edges", {i, i, i, i}, {i});
    add("osm_building_walk_spots", {i, i, i, i}, {i});
    add("osm_building_parts_tagged", {i, i, i, i, i}, {i});
    add("osm_world_surface_sample", {i, f, i, i}, {i});
    add("osm_world_frame", {i}, {i});
    add("osm_server_actors", {i, i, i}, {i});
    add("osm_server_actor_cue", {i, i}, {i});
    add("osm_server_walker_mode", {i}, {i});
    add("osm_player_view", {i}, {i});
    add("osm_speech_bubble", {i, i, f, i}, {i});
    add("osm_ui_prompt", {i, i, i});
    add("osm_ui_card_open", {i}, {i});
    add("osm_ui_card_close", {});
    add("osm_store_get", {i, i, i}, {i});
    add("osm_store_set", {i, i, i}, {i});
    add("osm_store_del", {i}, {i});
    add("osm_store_list", {i, i, i, i}, {i});
    add("osm_sound_play_in", {i, i, i, i, f, f, i}, {i});

    b.addRequiredStubs();

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (!mod)
        std::printf("  load failed: %s\n", err.toUtf8().constData());
    if (mod) {
        CHECK(mod->start(&err));
        mod->stop();
    }
}

TEST(wasm_memory_no_declared_max_clamped)
{
    WasmBuilder b;
    b.setMemory(1, false); // NO declared max
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("memory", 2, 0);
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> sb;
    WasmBuilder::opI32Const(sb, 4096);
    WasmBuilder::opMemGrow(sb);
    WasmBuilder::opI32Const(sb, -1);
    sb.push_back(0x46); // i32.eq
    WasmBuilder::opMemSize(sb);
    WasmBuilder::opI32Const(sb, 1);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opMemGrow(sb);
    WasmBuilder::opI32Const(sb, 1);
    sb.push_back(0x46);
    sb.push_back(0x71);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));

    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        mod->stop();
    }
}

TEST(wasm_rejects_start_section_and_init_ctors)
{
    MockHostState state;
    const OsmHost host = makeMockHost(&state);

    // 1. Wasm section 8 (start) must be rejected before instantiation (never executes).
    {
        WasmBuilder b;
        b.addRequiredStubs();
        const uint32_t tVoid = b.addType({});
        const uint32_t fBad = b.addFunc(tVoid, {0x03, 0x40, 0x0C, 0x00, 0x0B}); // infinite loop if ever executed
        b.setStartFunc(fBad);
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("start section")));
    }

    // 2. Exported __post_instantiate must be rejected.
    {
        WasmBuilder b;
        b.addRequiredStubs();
        const uint32_t tVoid = b.addType({});
        b.addExport("__post_instantiate", 0, b.addFunc(tVoid, {0x03, 0x40, 0x0C, 0x00, 0x0B}));
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("__post_instantiate")));
    }

    // 3. Exported __wasm_call_ctors must be rejected.
    {
        WasmBuilder b;
        b.addRequiredStubs();
        const uint32_t tVoid = b.addType({});
        b.addExport("__wasm_call_ctors", 0, b.addFunc(tVoid, {0x03, 0x40, 0x0C, 0x00, 0x0B}));
        QString err;
        CHECK(!WasmMod::load(b.build(), &host, &err));
        CHECK(err.contains(QStringLiteral("__wasm_call_ctors")));
    }
}

TEST(wasm_mesh_create_nested_oob_and_heap_amp_rejected)
{
    WasmBuilder b;
    const uint32_t tMeshCreate = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impMeshCreate = b.addFuncImport("osm", "osm_mesh_create", tMeshCreate);

    // 192 pages = 12 MiB so aliased pos/norm/uv pointers (each 12 MiB) all fit inside linear memory,
    // while their combined allocation (36 MiB + indices) exceeds the 32 MiB pack cap.
    b.setMemory(193);

    constexpr uint32_t kBase = 0x1000;
    constexpr uint32_t kIdx = 0x1200;
    std::vector<uint8_t> idx(12, 0);
    putLeU32(idx, 0, 0); putLeU32(idx, 4, 1); putLeU32(idx, 8, 2);
    b.addDataBytes(kIdx, idx);

    std::vector<uint8_t> baseDesc(48, 0);
    putLeU32(baseDesc, 0, kBase);  // pos
    putLeU32(baseDesc, 12, 3);     // vertex_count
    putLeU32(baseDesc, 16, kIdx);  // idx
    putLeU32(baseDesc, 20, 3);     // index_count

    auto putDesc = [&](uint32_t addr, std::vector<uint8_t> d) { b.addDataBytes(addr, std::move(d)); };

    // OOB normals
    { auto d = baseDesc; putLeU32(d, 4, 0xFFFFFF00u); putDesc(0x200, std::move(d)); }
    // OOB uvs
    { auto d = baseDesc; putLeU32(d, 8, 0xFFFFFF00u); putDesc(0x240, std::move(d)); }
    // OOB indices
    { auto d = baseDesc; putLeU32(d, 16, 0xFFFFFF00u); putDesc(0x280, std::move(d)); }
    // OOB texture_rgba
    { auto d = baseDesc; putLeU32(d, 24, 0xFFFFFF00u); putLeU32(d, 28, 4); putLeU32(d, 32, 4); putDesc(0x2C0, std::move(d)); }
    // Unterminated pack_id at end of memory
    b.addDataBytes(193u * 65536u - 16u, std::vector<uint8_t>(16, uint8_t('p')));
    { auto d = baseDesc; putLeU32(d, 44, 193u * 65536u - 16u); putDesc(0x300, std::move(d)); }
    // Aliased pointers > 32 MiB combined (vertex_count=1000000: pos=12MB, norm=12MB, uv=8MB + idx=12B > 32MB; actually use 1048576: 12+12+8+12B > 32MB)
    {
        auto d = baseDesc;
        putLeU32(d, 0, kBase);
        putLeU32(d, 4, kBase);
        putLeU32(d, 8, kBase);
        putLeU32(d, 12, 1048576u);
        putLeU32(d, 16, kIdx);
        putLeU32(d, 20, 3u);
        putDesc(0x340, std::move(d));
    }
    // Triangle count > 200000 (index_count = 600003)
    {
        auto d = baseDesc;
        putLeU32(d, 20, 600003u);
        putDesc(0x380, std::move(d));
    }

    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x400);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> sb;
    const uint32_t addrs[] = {0x200, 0x240, 0x280, 0x2C0, 0x300, 0x340, 0x380};
    for (size_t i = 0; i < 7; ++i) {
        WasmBuilder::opI32Const(sb, int32_t(addrs[i]));
        WasmBuilder::opCall(sb, impMeshCreate);
        WasmBuilder::opI32Const(sb, 0);
        sb.push_back(0x46); // i32.eq
        if (i > 0)
            sb.push_back(0x71); // i32.and
    }
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(state.meshCreateCalls == 0);
        mod->stop();
    }
}

TEST(wasm_scratch_zero_or_oob_rejected)
{
    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    const auto makeWithScratch = [](uint32_t retAddr) {
        WasmBuilder b;
        b.setMemory(1);
        b.addExport("memory", 2, 0);
        const uint32_t tVoid = b.addType({});
        const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
        const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
        const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
        const uint32_t tI = b.addType({WasmBuilder::kI32});
        const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
        b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
        std::vector<uint8_t> sc;
        WasmBuilder::opI32Const(sc, int32_t(retAddr));
        b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));
        std::vector<uint8_t> st;
        WasmBuilder::opI32Const(st, 1);
        b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(st)));
        b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
        b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
        b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
        b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
        b.addExport("osm_event", 0, b.addFunc(tII, {}));
        return b.build();
    };

    OsmDisplayInfo info = {};
    info.size = sizeof(info);
    OsmEvent ev = {};
    ev.size = sizeof(ev);

    for (uint32_t badAddr : {0u, 0xFFFFu}) {
        QString err;
        auto mod = WasmMod::load(makeWithScratch(badAddr), &host, &err);
        CHECK(mod != nullptr);
        if (mod) {
            CHECK(mod->start(&err));
            CHECK(!mod->displayOpen(1u, &info, &err));
            CHECK(!mod->event(1u, &ev, &err));
            mod->stop();
        }
    }
}

TEST(wasm_start_returning_zero_fails_closed)
{
    WasmBuilder b;
    const uint32_t tLog = b.addType({WasmBuilder::kI32});
    const uint32_t impLog = b.addFuncImport("osm", "osm_log", tLog);
    b.setMemory(1);
    b.addData(0x100, "stopped", 8);
    b.addExport("memory", 2, 0);

    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));
    std::vector<uint8_t> st;
    WasmBuilder::opI32Const(st, 0); // refuse to start
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(st)));
    std::vector<uint8_t> stopBody;
    WasmBuilder::opI32Const(stopBody, 0x100);
    WasmBuilder::opCall(stopBody, impLog);
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, std::move(stopBody)));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    MockHostState state;
    const OsmHost host = makeMockHost(&state);
    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(!mod->start(&err));
        CHECK(err.contains(QStringLiteral("osm_mod_start returned 0")));
        mod->stop(); // must NOT invoke osm_mod_stop
        CHECK(state.logs.isEmpty());
    }
}

TEST(wasm_map_galaxy_zero_max_bytes_and_bridge_guards)
{
    struct ExtraState
    {
        int galaxyCalls = 0;
        int walkRoomCalls = 0;
        int storeSetCalls = 0;
    } extra;

    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.self = &extra;
    host.map_galaxy = [](void* self, uint32_t* w, uint32_t* h, float* r, float* c, uint8_t*, uint32_t) -> int {
        static_cast<ExtraState*>(self)->galaxyCalls++;
        if (w) *w = 8;
        if (h) *h = 8;
        if (r) *r = 50000.f;
        if (c) *c = 10000.f;
        return 1;
    };
    host.ship_walk_rooms = [](void* self, OsmShip, OsmWalkRoom*, uint32_t, uint32_t) -> uint32_t {
        static_cast<ExtraState*>(self)->walkRoomCalls++;
        return 0;
    };
    host.store_set = [](void* self, const char*, const uint8_t*, uint32_t) -> uint32_t {
        static_cast<ExtraState*>(self)->storeSetCalls++;
        return 1;
    };
    host.image_decode = [](void*, const uint8_t*, uint32_t, uint32_t*, uint32_t*, uint8_t*, uint32_t) -> uint32_t {
        return 1;
    };
    host.map_here = [](void*, OsmShip, float*, uint32_t*) -> int {
        return 0;
    };
    host.parts_tagged = [](void*, OsmShip, const char*, OsmTaggedPart* out, uint32_t stride, uint32_t most) -> uint32_t {
        if (out && most > 0 && stride >= sizeof(OsmTaggedPart)) {
            OsmTaggedPart tp = {};
            tp.part = 9;
            // Place a 2-byte UTF-8 char (0xC3 0xA9 = 'é') spanning bytes [3..4] of group so groupCap=5 cuts cleanly before it.
            std::memcpy(tp.group, "abc\xC3\xA9""xyz", 8);
            std::memcpy(out, &tp, sizeof(tp));
        }
        return 1;
    };

    WasmBuilder b;
    const uint32_t tGalaxy = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tBatch = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tParts = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tStoreSet = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tImg = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tHere = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});

    const uint32_t impGalaxy = b.addFuncImport("osm", "osm_map_galaxy", tGalaxy);
    const uint32_t impWalkRooms = b.addFuncImport("osm", "osm_ship_walk_rooms", tBatch);
    const uint32_t impParts = b.addFuncImport("osm", "osm_parts_tagged", tParts);
    const uint32_t impStoreSet = b.addFuncImport("osm", "osm_store_set", tStoreSet);
    const uint32_t impImg = b.addFuncImport("osm", "osm_image_decode", tImg);
    const uint32_t impHere = b.addFuncImport("osm", "osm_map_here", tHere);

    b.setMemory(1);
    // Pre-seed sentinel values for image_decode (outW/outH) and map_here (at/selected).
    std::vector<uint8_t> sent(16, 0x77);
    b.addDataBytes(0x300, sent);
    b.addDataBytes(0x320, sent);
    // Unterminated store key right at end of memory [65520..65535].
    b.addDataBytes(65520, std::vector<uint8_t>(16, uint8_t('K')));

    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    constexpr uint32_t kShortStride = uint32_t(offsetof(OsmTaggedPart, group) + 5); // groupCap = 5 ("abc\0" after UTF-8 trim)
    std::vector<uint8_t> sb;

    // 1. osm_map_galaxy with rgbaPtr=0x200, maxBytes=0 -> 0 (host not called)
    WasmBuilder::opI32Const(sb, 0x100);
    WasmBuilder::opI32Const(sb, 0x104);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0x200);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opCall(sb, impGalaxy);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);

    // 2. osm_map_galaxy with rgbaPtr=0, maxBytes=0 -> 1 (dimension query)
    WasmBuilder::opI32Const(sb, 0x100);
    WasmBuilder::opI32Const(sb, 0x104);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opCall(sb, impGalaxy);
    WasmBuilder::opI32Const(sb, 1);
    sb.push_back(0x46);
    sb.push_back(0x71);

    // 3. osm_ship_walk_rooms with stride = 1, 2, 3 -> 0 (host not called)
    for (int stVal = 1; stVal <= 3; ++stVal) {
        WasmBuilder::opI32Const(sb, 1);
        WasmBuilder::opI32Const(sb, 0x400);
        WasmBuilder::opI32Const(sb, stVal);
        WasmBuilder::opI32Const(sb, 1);
        WasmBuilder::opCall(sb, impWalkRooms);
        WasmBuilder::opI32Const(sb, 0);
        sb.push_back(0x46);
        sb.push_back(0x71);
    }

    // 4. osm_parts_tagged with short stride (offsetof(group)+5) -> group[4]==0 and split UTF-8 trimmed at group[3]==0
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0x500);
    WasmBuilder::opI32Const(sb, int32_t(kShortStride));
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opCall(sb, impParts);
    WasmBuilder::opI32Const(sb, 1);
    sb.push_back(0x46);
    sb.push_back(0x71);
    // Check byte at group[0..2] == "abc", group[3] == 0 (trimmed before incomplete 2-byte UTF-8 lead 0xC3), and group[4] == 0
    for (int gi = 0; gi < 3; ++gi) {
        const uint8_t want = uint8_t("abc"[gi]);
        WasmBuilder::opI32Const(sb, int32_t(0x500 + offsetof(OsmTaggedPart, group) + gi));
        sb.push_back(0x2D); sb.push_back(0x00); sb.push_back(0x00); // i32.load8_u
        WasmBuilder::opI32Const(sb, int32_t(want));
        sb.push_back(0x46);
        sb.push_back(0x71);
    }
    WasmBuilder::opI32Const(sb, int32_t(0x500 + offsetof(OsmTaggedPart, group) + 3));
    sb.push_back(0x2D); sb.push_back(0x00); sb.push_back(0x00); // i32.load8_u
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, int32_t(0x500 + offsetof(OsmTaggedPart, group) + 4));
    sb.push_back(0x2D); sb.push_back(0x00); sb.push_back(0x00);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);

    // 5. osm_store_set with unterminated key -> 0 (host not called)
    WasmBuilder::opI32Const(sb, 65520);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opCall(sb, impStoreSet);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);

    // 6. osm_image_decode early reject (len=0) zeroes *outW and *outH
    WasmBuilder::opI32Const(sb, 0x100);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0x300);
    WasmBuilder::opI32Const(sb, 0x304);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opCall(sb, impImg);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, 0x300);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, 0x304);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);

    // 7. osm_map_here returning 0 zeroes at[0..2] and *selected_star
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0x320);
    WasmBuilder::opI32Const(sb, 0x32C);
    WasmBuilder::opCall(sb, impHere);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, 0x320);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    WasmBuilder::opI32Const(sb, 0x32C);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);

    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(extra.galaxyCalls == 1);
        CHECK(extra.walkRoomCalls == 0);
        CHECK(extra.storeSetCalls == 0);
        mod->stop();
    }
}

TEST(wasm_rejects_shared_and_memory64_flags)
{
    MockHostState state;
    const OsmHost host = makeMockHost(&state);

    // Build a valid 1-memory module with max=4 (flags=0x01) and patch section 5's flags byte.
    WasmBuilder b;
    b.setMemory(1, true, 4);
    b.addRequiredStubs();
    const QByteArray base = b.build();

    auto findMemFlagsOffset = [](const QByteArray& bytes) -> int {
        const auto* d = reinterpret_cast<const uint8_t*>(bytes.constData());
        int pos = 8;
        while (pos < bytes.size()) {
            const uint8_t id = d[pos++];
            uint32_t len = 0, shift = 0;
            while (pos < bytes.size()) {
                const uint8_t by = d[pos++];
                len |= uint32_t(by & 0x7Fu) << shift;
                if ((by & 0x80u) == 0)
                    break;
                shift += 7u;
            }
            if (id == 5u && pos + 1 < bytes.size())
                return pos + 1; // skip memCount (0x01)
            pos += int(len);
        }
        return -1;
    };

    const int flagsOff = findMemFlagsOffset(base);
    CHECK(flagsOff >= 0);
    if (flagsOff < 0)
        return;

    // flags = 0x02 (shared) and 0x03 (shared+max) must be rejected as shared memory.
    for (uint8_t fl : {uint8_t(0x02), uint8_t(0x03)}) {
        QByteArray bad = base;
        bad[flagsOff] = char(fl);
        QString err;
        CHECK(!WasmMod::load(bad, &host, &err));
        CHECK(err.contains(QStringLiteral("shared")));
    }
    // flags = 0x04 (memory64) and 0x05 (memory64+max) must be rejected as unsupported flags.
    for (uint8_t fl : {uint8_t(0x04), uint8_t(0x05)}) {
        QByteArray bad = base;
        bad[flagsOff] = char(fl);
        QString err;
        CHECK(!WasmMod::load(bad, &host, &err));
        CHECK(err.contains(QStringLiteral("flags")));
    }
}

TEST(wasm_map_route_caps_return_at_written)
{
    struct RouteState
    {
        int calls = 0;
    } rs;

    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.self = &rs;
    host.map_route = [](void* self, OsmShip, uint32_t* ids, uint32_t most) -> uint32_t {
        auto* s = static_cast<RouteState*>(self);
        s->calls++;
        if (ids && most > 0) {
            for (uint32_t i = 0; i < most; ++i)
                ids[i] = 1000u + i;
        }
        return 5000u;
    };

    WasmBuilder b;
    const uint32_t tRoute = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impRoute = b.addFuncImport("osm", "osm_map_route", tRoute);
    b.setMemory(1); // 64 KiB; 5000 * 4 = 20000 bytes fits at 0x4000
    const uint32_t sent = 0xDEADBEEFu;
    b.addData(0x4000 + 4096 * 4, &sent, 4);
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> sb;
    // Call osm_map_route(1, 0x4000, 5000): must return 4096 (capped at kMaxRouteChunk), not 5000.
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0x4000);
    WasmBuilder::opI32Const(sb, 5000);
    WasmBuilder::opCall(sb, impRoute);
    WasmBuilder::opI32Const(sb, 4096);
    sb.push_back(0x46);
    // Slot 4095 == 1000 + 4095
    WasmBuilder::opI32Const(sb, 0x4000 + 4095 * 4);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 1000 + 4095);
    sb.push_back(0x46);
    sb.push_back(0x71);
    // Slot 4096 still holds sentinel 0xDEADBEEF
    WasmBuilder::opI32Const(sb, 0x4000 + 4096 * 4);
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, int32_t(sent));
    sb.push_back(0x46);
    sb.push_back(0x71);

    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(rs.calls == 2);
        mod->stop();
    }
}

TEST(wasm_actors_submit_accepts_short_stride)
{
    struct ActorsState
    {
        int calls = 0;
        uint32_t lastStride = 0;
        uint32_t lastCount = 0;
        uint32_t firstId = 0;
        uint32_t firstArch = 0;
        uint32_t firstClip = 0;
    } as;

    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.self = &as;
    host.actors_submit = [](void* self, uint32_t, uint32_t, const OsmActorInstance* list, uint32_t stride, uint32_t count) -> uint32_t {
        auto* s = static_cast<ActorsState*>(self);
        s->calls++;
        s->lastStride = stride;
        s->lastCount = count;
        if (list && count > 0) {
            s->firstId = list[0].actor_id;
            s->firstArch = list[0].archetype;
            s->firstClip = list[0].clip_a;
        }
        return count;
    };

    WasmBuilder b;
    const uint32_t tAct = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impAct = b.addFuncImport("osm", "osm_actors_submit", tAct);
    b.setMemory(1);
    // Two 8-byte short records (actor_id, archetype) -> trailing fields must be zeroed.
    const uint32_t recs[4] = {0x11u, 0x22u, 0x33u, 0x44u};
    b.addData(0x400, recs, sizeof(recs));
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> sb;
    // stride = 3 -> rejected (returns 0, host not called)
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0x400);
    WasmBuilder::opI32Const(sb, 3);
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opCall(sb, impAct);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    // stride = 8, count = 2 -> accepted (returns 2)
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0x400);
    WasmBuilder::opI32Const(sb, 8);
    WasmBuilder::opI32Const(sb, 2);
    WasmBuilder::opCall(sb, impAct);
    WasmBuilder::opI32Const(sb, 2);
    sb.push_back(0x46);
    sb.push_back(0x71);

    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(as.calls == 1);
        CHECK(as.lastStride == uint32_t(sizeof(OsmActorInstance)));
        CHECK(as.lastCount == 2u);
        CHECK(as.firstId == 0x11u);
        CHECK(as.firstArch == 0x22u);
        CHECK(as.firstClip == 0u);
        mod->stop();
    }
}

TEST(wasm_logover_respects_host_permissions_and_dedupes)
{
    QStringList logs;
    Manifest mf;
    mf.id = QStringLiteral("overtest");
    mf.uses = UseHolograms; // intentionally NO UsePanels
    Host::Needs needs;
    needs.log = [&](const QString& line) { logs.append(line); };
    Host realHost(mf, needs);
    realHost.opened(1, 1);

    WasmBuilder b;
    const uint32_t tPix = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {});
    const uint32_t tSB = b.addType({WasmBuilder::kI32}, {});
    const uint32_t tSL = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kF32, WasmBuilder::kI32}, {});
    const uint32_t tSE = b.addType({}, {});
    const uint32_t impPix = b.addFuncImport("osm", "osm_panel_pixels", tPix);
    const uint32_t impSB = b.addFuncImport("osm", "osm_scene_begin", tSB);
    const uint32_t impSL = b.addFuncImport("osm", "osm_scene_lines", tSL);
    const uint32_t impSE = b.addFuncImport("osm", "osm_scene_end", tSE);
    b.setMemory(4); // 256 KiB >= 20000 * 12 = 240000 bytes
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> drawBody;
    // 1. Oversized osm_panel_pixels without UsePanels -> must NOT log "2,048 pixels"
    WasmBuilder::opI32Const(drawBody, 4096);
    WasmBuilder::opI32Const(drawBody, 4);
    WasmBuilder::opI32Const(drawBody, 0x100);
    WasmBuilder::opCall(drawBody, impPix);
    // 2. Scene with m_points == 2 then 20002 line points -> must log "20,000 points" ONCE (not twice)
    WasmBuilder::opI32Const(drawBody, 1);
    WasmBuilder::opCall(drawBody, impSB);
    WasmBuilder::opI32Const(drawBody, 0x100);
    WasmBuilder::opI32Const(drawBody, 2);
    WasmBuilder::opF32Const(drawBody, 1.f);
    WasmBuilder::opI32Const(drawBody, int32_t(0xFFFFFFFFu));
    WasmBuilder::opCall(drawBody, impSL);
    WasmBuilder::opI32Const(drawBody, 0x100);
    WasmBuilder::opI32Const(drawBody, 20002);
    WasmBuilder::opF32Const(drawBody, 1.f);
    WasmBuilder::opI32Const(drawBody, int32_t(0xFFFFFFFFu));
    WasmBuilder::opCall(drawBody, impSL);
    WasmBuilder::opCall(drawBody, impSE);

    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, {0x41, 0x01}));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, std::move(drawBody)));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QString err;
    auto mod = WasmMod::load(b.build(), realHost.table(), &err, &Host::reportWasmOver);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        realHost.enter();
        CHECK(mod->displayDraw(1, 0.0, &err));
        realHost.leave();
        int largePicLogs = 0, manyPtsLogs = 0, noPermLogs = 0;
        for (const QString& line : logs) {
            if (line.contains(QStringLiteral("2,048")))
                largePicLogs++;
            if (line.contains(QStringLiteral("20,000 points")))
                manyPtsLogs++;
            if (line.contains(QStringLiteral("isn't in uses")))
                noPermLogs++;
        }
        CHECK(largePicLogs == 0);
        CHECK(noPermLogs == 1);
        CHECK(manyPtsLogs == 1);
        mod->stop();
    }
}

TEST(wasm_ship_triangles_shrinks_mid_chunk)
{
    struct TriState
    {
        int calls = 0;
        uint32_t lastCopiedCount = 0;
    } ts;

    MockHostState state;
    OsmHost host = makeMockHost(&state);
    host.self = &ts;
    host.ship_triangles = [](void* self, OsmShip, uint32_t first, float* xyz, uint32_t most) -> uint32_t {
        auto* s = static_cast<TriState*>(self);
        s->calls++;
        if (!xyz || most == 0)
            return 5000u; // initial claim: 5000 triangles (forces >1 chunk since kMaxTriChunk=4096)
        if (first == 0) {
            std::fill(xyz, xyz + size_t(most) * 9u, 1.f);
            return 5000u;
        }
        // Shrink total mid-copy to 4098 so only 2 triangles of chunk 2 are valid!
        std::fill(xyz, xyz + 18u, 2.f);
        std::fill(xyz + 18u, xyz + size_t(most) * 9u, 999.f);
        return 4098u;
    };

    WasmBuilder b;
    const uint32_t tTri = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t impTri = b.addFuncImport("osm", "osm_ship_triangles", tTri);
    b.setMemory(4); // 256 KiB >= 5000 * 36 = 180000 bytes
    b.addExport("memory", 2, 0);
    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x100);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    // osm_ship_triangles(1, 0, 0x1000, 5000) == 4098, triangle 4097 == 2.0f, triangle 4098 untouched (0)
    std::vector<uint8_t> sb;
    WasmBuilder::opI32Const(sb, 1);
    WasmBuilder::opI32Const(sb, 0);
    WasmBuilder::opI32Const(sb, 0x1000);
    WasmBuilder::opI32Const(sb, 5000);
    WasmBuilder::opCall(sb, impTri);
    WasmBuilder::opI32Const(sb, 4098);
    sb.push_back(0x46);
    // Word at 0x1000 + 4097 * 36 == bit-pattern of 2.0f (0x40000000)
    WasmBuilder::opI32Const(sb, int32_t(0x1000 + 4097 * 36));
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, int32_t(0x40000000));
    sb.push_back(0x46);
    sb.push_back(0x71);
    // Word at 0x1000 + 4098 * 36 MUST stay 0 (not stale 999.f!)
    WasmBuilder::opI32Const(sb, int32_t(0x1000 + 4098 * 36));
    WasmBuilder::opI32Load(sb, 2, 0);
    WasmBuilder::opI32Const(sb, 0);
    sb.push_back(0x46);
    sb.push_back(0x71);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QString err;
    auto mod = WasmMod::load(b.build(), &host, &err);
    CHECK(mod != nullptr);
    if (mod) {
        CHECK(mod->start(&err));
        CHECK(ts.calls == 3);
        mod->stop();
    }
}

TEST(wasm_concurrent_watchdog_two_threads)
{
    WasmBuilder inf;
    inf.setMemory(1);
    inf.addExport("memory", 2, 0);
    const uint32_t tVoid = inf.addType({});
    const uint32_t tI32Ret = inf.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = inf.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = inf.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = inf.addType({WasmBuilder::kI32});
    const uint32_t tIF = inf.addType({WasmBuilder::kI32, WasmBuilder::kF64});
    inf.addExport("_initialize", 0, inf.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    inf.addExport("osm_mod_scratch", 0, inf.addFunc(tI32I32, std::move(sc)));
    std::vector<uint8_t> st;
    WasmBuilder::opI32Const(st, 1);
    inf.addExport("osm_mod_start", 0, inf.addFunc(tI32Ret, std::move(st)));
    inf.addExport("osm_mod_stop", 0, inf.addFunc(tVoid, {}));
    inf.addExport("osm_display_open", 0, inf.addFunc(tII, {}));
    inf.addExport("osm_display_close", 0, inf.addFunc(tI, {}));
    inf.addExport("osm_display_draw", 0, inf.addFunc(tIF, {0x03, 0x40, 0x0C, 0x00, 0x0B}));
    inf.addExport("osm_event", 0, inf.addFunc(tII, {}));
    const QByteArray bytes = inf.build();

    MockHostState stateA, stateB;
    const OsmHost hostA = makeMockHost(&stateA);
    const OsmHost hostB = makeMockHost(&stateB);

    struct Worker final : public QThread
    {
        QByteArray wasm;
        const OsmHost* host = nullptr;
        bool loaded = false;
        bool started = false;
        bool drawOk = true;
        bool timedOutMsg = false;
        qint64 elapsedMs = 0;

        void run() override
        {
            QString err;
            auto mod = WasmMod::load(wasm, host, &err);
            loaded = mod != nullptr;
            if (!mod)
                return;
            started = mod->start(&err);
            if (!started)
                return;
            QElapsedTimer t;
            t.start();
            drawOk = mod->displayDraw(1u, 0.0, &err);
            elapsedMs = t.elapsed();
            timedOutMsg = err.contains(QStringLiteral("time"), Qt::CaseInsensitive);
            mod->stop();
        }
    };

    Worker a, b;
    a.wasm = bytes; a.host = &hostA;
    b.wasm = bytes; b.host = &hostB;
    a.start();
    b.start();
    a.wait();
    b.wait();

    std::printf("  [concurrent watchdog] A=%lld ms, B=%lld ms\n", static_cast<long long>(a.elapsedMs), static_cast<long long>(b.elapsedMs));
    CHECK(a.loaded && a.started && !a.drawOk && a.timedOutMsg && a.elapsedMs >= 900 && a.elapsedMs < 3500);
    CHECK(b.loaded && b.started && !b.drawOk && b.timedOutMsg && b.elapsedMs >= 900 && b.elapsedMs < 3500);
}

namespace {

struct EnvGuard
{
    const char* name;
    bool hadValue = false;
    QByteArray prev;
    EnvGuard(const char* n, const char* v) : name(n), hadValue(qEnvironmentVariableIsSet(n)), prev(qgetenv(n))
    {
        if (v)
            qputenv(name, v);
        else
            qunsetenv(name);
    }
    ~EnvGuard()
    {
        if (hadValue)
            qputenv(name, prev);
        else
            qunsetenv(name);
    }
};

const Binding& noGameForWasmLoader()
{
    static const Binding b;
    return b;
}

QString builtGoodNativePath()
{
    const QByteArray set = qgetenv("TEST_MODS");
    const QDir dir(set.isEmpty() ? check::repo() + QStringLiteral("/hook/build/test-mods") : QString::fromLocal8Bit(set));
#ifdef _WIN32
    return dir.filePath(QStringLiteral("good/good.dll"));
#else
    return dir.filePath(QStringLiteral("good/good.so"));
#endif
}

void writeLoaderFile(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        throw std::runtime_error("can't write " + path.toStdString());
}

void writeLoaderManifest(const QString& modDir, const QString& id, const QStringList& uses, const QString& nativeName,
                         const QString& previewName, const QString& wasmName, const QJsonArray& displays = {})
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), id);
    o.insert(QStringLiteral("name"), id);
    o.insert(QStringLiteral("description"), QStringLiteral("Loader WASM integration test mod."));
    o.insert(QStringLiteral("version"), QStringLiteral("1.0.0"));
    o.insert(QStringLiteral("api"), QJsonArray{1, 3});
    o.insert(QStringLiteral("displays"), displays);
    o.insert(QStringLiteral("uses"), QJsonArray::fromStringList(uses));
#ifdef _WIN32
    o.insert(QStringLiteral("native"), nativeName.isEmpty() ? QJsonValue::Null : QJsonValue(nativeName));
    o.insert(QStringLiteral("native_linux"), QJsonValue::Null);
#else
    o.insert(QStringLiteral("native"), QJsonValue::Null);
    o.insert(QStringLiteral("native_linux"), nativeName.isEmpty() ? QJsonValue::Null : QJsonValue(nativeName));
#endif
    o.insert(QStringLiteral("preview"), previewName.isEmpty() ? QJsonValue::Null : QJsonValue(previewName));
    if (!wasmName.isEmpty())
        o.insert(QStringLiteral("wasm"), wasmName);
    o.insert(QStringLiteral("options"), QJsonArray{});
    o.insert(QStringLiteral("mixins"), QJsonArray{});
    o.insert(QStringLiteral("files"), QJsonObject{});
    writeLoaderFile(modDir + QStringLiteral("/mod.json"), QJsonDocument(o).toJson());
}

QByteArray buildLoaderTestWasm(const char* logMsg, int startReturn = 1, bool setLightOnStart = false, bool trapOnStart = false, bool infDraw = false)
{
    WasmBuilder b;
    const uint32_t tLog = b.addType({WasmBuilder::kI32});
    const uint32_t impLog = b.addFuncImport("osm", "osm_log", tLog);
    uint32_t impLight = 0;
    if (setLightOnStart) {
        const uint32_t tLight = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32});
        impLight = b.addFuncImport("osm", "osm_light_set", tLight);
    }

    b.setMemory(1);
    b.addData(0x100, logMsg, std::strlen(logMsg) + 1);
    if (setLightOnStart) {
        std::vector<uint8_t> light(sizeof(OsmLight), 0);
        putLeF32(light, 24, 1.0f);  // rgb[0]
        putLeF32(light, 36, 30.0f); // range_ft
        b.addDataBytes(0x200, std::move(light));
    }
    b.addExport("memory", 2, 0);

    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0x2000);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> sb;
    WasmBuilder::opI32Const(sb, 0x100);
    WasmBuilder::opCall(sb, impLog);
    if (setLightOnStart) {
        WasmBuilder::opI32Const(sb, 1);
        WasmBuilder::opI32Const(sb, 0);
        WasmBuilder::opI32Const(sb, 0x200);
        WasmBuilder::opCall(sb, impLight);
    }
    if (trapOnStart)
        sb.push_back(0x00); // unreachable
    WasmBuilder::opI32Const(sb, startReturn);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(sb)));

    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, {}));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    std::vector<uint8_t> drawBody;
    if (infDraw)
        drawBody = {0x03, 0x40, 0x0C, 0x00, 0x0B};
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, std::move(drawBody)));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));
    return b.build();
}

} // namespace

TEST(loader_prefers_wasm_and_honors_prefer_native)
{
    const QString goodNative = builtGoodNativePath();
    CHECK(QFile::exists(goodNative));
    QTemporaryDir tmp;
    const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
    const QString modDir = modsDir.filePath(QStringLiteral("dual"));
    QDir().mkpath(modDir);
#ifdef _WIN32
    const QString nativeName = QStringLiteral("dual.dll");
#else
    const QString nativeName = QStringLiteral("dual.so");
#endif
    CHECK(QFile::copy(goodNative, modDir + QLatin1Char('/') + nativeName));
    writeLoaderFile(modDir + QStringLiteral("/dual.wasm"), buildLoaderTestWasm("from-wasm"));
    writeLoaderManifest(modDir, QStringLiteral("dual"), {QStringLiteral("ship"), QStringLiteral("panels")}, nativeName, QString(), QStringLiteral("dual.wasm"));

    {
        EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
        QStringList logs;
        Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
        loader.start(modsDir);
        CHECK(loader.running() == QStringList{QStringLiteral("dual")});
        CHECK(logs.join(QLatin1Char('\n')).contains(QStringLiteral("[wasm]")));
        CHECK(logs.contains(QStringLiteral("dual: from-wasm")));
        CHECK(!logs.contains(QStringLiteral("dual: start")));
        loader.stop();
    }
    {
        EnvGuard guard("DRYDOCK_PREFER_NATIVE", "1");
        QStringList logs;
        Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
        loader.start(modsDir);
        CHECK(loader.running() == QStringList{QStringLiteral("dual")});
        CHECK(logs.join(QLatin1Char('\n')).contains(QStringLiteral("[native]")));
        CHECK(logs.contains(QStringLiteral("dual: start")));
        CHECK(!logs.contains(QStringLiteral("dual: from-wasm")));
        loader.stop();
    }
}

TEST(loader_wasm_fails_closed_never_falls_back_to_native)
{
    const QString goodNative = builtGoodNativePath();
    CHECK(QFile::exists(goodNative));
#ifdef _WIN32
    const QString nativeName = QStringLiteral("fc.dll");
#else
    const QString nativeName = QStringLiteral("fc.so");
#endif
    const float eye[3] = {0.f, 0.f, 0.f};
    draw::CollectedLight lights[4] = {};

    const auto runCase = [&](const QByteArray* wasmBytes, const QString& fieldPreview, const QString& fieldWasm, bool checkLightsCleared) {
        QTemporaryDir tmp;
        const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
        const QString modDir = modsDir.filePath(QStringLiteral("fc"));
        QDir().mkpath(modDir);
        CHECK(QFile::copy(goodNative, modDir + QLatin1Char('/') + nativeName));
        if (wasmBytes)
            writeLoaderFile(modDir + QStringLiteral("/fc.wasm"), *wasmBytes);
        writeLoaderManifest(modDir, QStringLiteral("fc"), {QStringLiteral("lights"), QStringLiteral("panels")}, nativeName, fieldPreview, fieldWasm);
        EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
        QStringList logs;
        Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
        loader.start(modsDir);
        const QString all = logs.join(QLatin1Char('\n'));
        CHECK(loader.running().isEmpty());
        CHECK(!all.contains(QStringLiteral("fc: start")));
        CHECK(!all.contains(QStringLiteral("[native]")));
        CHECK(all.contains(QStringLiteral("doesn't run")));
        if (checkLightsCleared)
            CHECK(loader.lights()->collectForShip(1, eye, true, lights, 4) == 0u);
        loader.stop();
    };

    // 1. Missing .wasm declared via "wasm"
    runCase(nullptr, QString(), QStringLiteral("fc.wasm"), false);
    // 2. Missing .wasm declared via "preview"
    runCase(nullptr, QStringLiteral("fc.wasm"), QString(), false);
    // 3. Invalid .wasm bytes
    const QByteArray badBytes("not-wasm-bytecode");
    runCase(&badBytes, QString(), QStringLiteral("fc.wasm"), false);
    // 4. Traps during osm_mod_start after setting a light -> stopModResources() clears light, never falls back
    const QByteArray trapBytes = buildLoaderTestWasm("trap-start", 1, true, true, false);
    runCase(&trapBytes, QString(), QStringLiteral("fc.wasm"), true);
    // 5. Returns 0 from osm_mod_start after setting a light -> stopModResources() clears light, never falls back
    const QByteArray zeroBytes = buildLoaderTestWasm("zero-start", 0, true, false, false);
    runCase(&zeroBytes, QString(), QStringLiteral("fc.wasm"), true);

    // 6. Runtime timeout in osm_display_draw -> marks mod out, clears light, never falls back
    {
        QTemporaryDir tmp;
        const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
        const QString modDir = modsDir.filePath(QStringLiteral("fc"));
        QDir().mkpath(modDir);
        CHECK(QFile::copy(goodNative, modDir + QLatin1Char('/') + nativeName));
        writeLoaderFile(modDir + QStringLiteral("/fc.wasm"), buildLoaderTestWasm("loop-draw", 1, true, false, true));
        const QJsonArray displays{QJsonObject{{QStringLiteral("kind"), QStringLiteral("fc")}, {QStringLiteral("hologram"), false}}};
        writeLoaderManifest(modDir, QStringLiteral("fc"), {QStringLiteral("lights"), QStringLiteral("panels")}, nativeName, QString(), QStringLiteral("fc.wasm"), displays);
        EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
        QStringList logs;
        Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
        loader.start(modsDir);
        CHECK(loader.running() == QStringList{QStringLiteral("fc")});
        CHECK(loader.lights()->collectForShip(1, eye, true, lights, 4) == 1u);

        ship::Design design;
        design.id = 1;
        design.parts = 1;
        ship::Face f;
        f.part = 1;
        f.tag.kind = QStringLiteral("fc");
        for (int i = 0; i < 16; i += 5)
            f.toShip[i] = 1;
        f.widthFt = 4;
        f.heightFt = 2;
        design.faces.append(f);
        const double idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        loader.shown(1, design, {}, idMat, 1.0);
        CHECK(loader.running().isEmpty());
        CHECK(loader.lights()->collectForShip(1, eye, true, lights, 4) == 0u);
        const QString all = logs.join(QLatin1Char('\n'));
        CHECK(all.contains(QStringLiteral("[wasm]")) && all.contains(QStringLiteral("timed out")));
        CHECK(!all.contains(QStringLiteral("fc: start")));
        loader.stop();
    }
}

TEST(loader_mixin_mod_always_loads_native_even_with_wasm)
{
    const QString goodNative = builtGoodNativePath();
    CHECK(QFile::exists(goodNative));
    QTemporaryDir tmp;
    const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
    const QString modDir = modsDir.filePath(QStringLiteral("mx"));
    QDir().mkpath(modDir);
#ifdef _WIN32
    const QString nativeName = QStringLiteral("mx.dll");
#else
    const QString nativeName = QStringLiteral("mx.so");
#endif
    CHECK(QFile::copy(goodNative, modDir + QLatin1Char('/') + nativeName));
    writeLoaderFile(modDir + QStringLiteral("/mx.wasm"), buildLoaderTestWasm("from-wasm"));
    writeLoaderManifest(modDir, QStringLiteral("mx"), {QStringLiteral("mixins")}, nativeName, QString(), QStringLiteral("mx.wasm"));

    EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
    QStringList logs;
    Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
    loader.start(modsDir);
    const QString all = logs.join(QLatin1Char('\n'));
    // good.{dll,so} has no osm_mod_native: proves Loader chose native and never loaded mx.wasm.
    CHECK(loader.running().isEmpty());
    CHECK(all.contains(QStringLiteral("osm_mod_native")));
    CHECK(!all.contains(QStringLiteral("from-wasm")));
    CHECK(!all.contains(QStringLiteral("[wasm]")));
    loader.stop();
}

TEST(loader_wasm_only_non_mixin_mod_runs)
{
    QTemporaryDir tmp;
    const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
    const QString modDir = modsDir.filePath(QStringLiteral("wonly"));
    QDir().mkpath(modDir);
    writeLoaderFile(modDir + QStringLiteral("/wonly.wasm"), buildLoaderTestWasm("only-wasm"));
    writeLoaderManifest(modDir, QStringLiteral("wonly"), {QStringLiteral("ship"), QStringLiteral("panels")}, QString(), QString(), QStringLiteral("wonly.wasm"));

    // Even with DRYDOCK_PREFER_NATIVE=1, a WASM-only mod still loads via WasmMod.
    EnvGuard guard("DRYDOCK_PREFER_NATIVE", "1");
    QStringList logs;
    Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
    loader.start(modsDir);
    CHECK(loader.running() == QStringList{QStringLiteral("wonly")});
    const QString all = logs.join(QLatin1Char('\n'));
    CHECK(all.contains(QStringLiteral("[wasm]")));
    CHECK(logs.contains(QStringLiteral("wonly: only-wasm")));
    loader.stop();
}

TEST(loader_scratch_zero_abandons_without_stop)
{
    WasmBuilder b;
    const uint32_t tLog = b.addType({WasmBuilder::kI32});
    const uint32_t tLight = b.addType({WasmBuilder::kI32, WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t impLog = b.addFuncImport("osm", "osm_log", tLog);
    const uint32_t impLight = b.addFuncImport("osm", "osm_light_set", tLight);

    b.setMemory(1);
    const char* stopMsg = "stop-called";
    b.addData(0x100, stopMsg, std::strlen(stopMsg) + 1);
    std::vector<uint8_t> light(sizeof(OsmLight), 0);
    putLeF32(light, 24, 1.0f);  // rgb[0]
    putLeF32(light, 36, 30.0f); // range_ft
    b.addDataBytes(0x200, std::move(light));
    b.addExport("memory", 2, 0);

    const uint32_t tVoid = b.addType({});
    const uint32_t tI32Ret = b.addType({}, {WasmBuilder::kI32});
    const uint32_t tI32I32 = b.addType({WasmBuilder::kI32}, {WasmBuilder::kI32});
    const uint32_t tII = b.addType({WasmBuilder::kI32, WasmBuilder::kI32});
    const uint32_t tI = b.addType({WasmBuilder::kI32});
    const uint32_t tIF = b.addType({WasmBuilder::kI32, WasmBuilder::kF64});

    b.addExport("_initialize", 0, b.addFunc(tVoid, {}));
    // Return 0 from osm_mod_scratch so display_open fails inside pushStructToScratch().
    std::vector<uint8_t> sc;
    WasmBuilder::opI32Const(sc, 0);
    b.addExport("osm_mod_scratch", 0, b.addFunc(tI32I32, std::move(sc)));

    std::vector<uint8_t> startBody;
    WasmBuilder::opI32Const(startBody, 1);
    WasmBuilder::opI32Const(startBody, 0);
    WasmBuilder::opI32Const(startBody, 0x200);
    WasmBuilder::opCall(startBody, impLight);
    WasmBuilder::opI32Const(startBody, 1);
    b.addExport("osm_mod_start", 0, b.addFunc(tI32Ret, std::move(startBody)));

    std::vector<uint8_t> stopBody;
    WasmBuilder::opI32Const(stopBody, 0x100);
    WasmBuilder::opCall(stopBody, impLog);
    b.addExport("osm_mod_stop", 0, b.addFunc(tVoid, std::move(stopBody)));
    b.addExport("osm_display_open", 0, b.addFunc(tII, {}));
    b.addExport("osm_display_close", 0, b.addFunc(tI, {}));
    b.addExport("osm_display_draw", 0, b.addFunc(tIF, {}));
    b.addExport("osm_event", 0, b.addFunc(tII, {}));

    QTemporaryDir tmp;
    const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
    const QString modDir = modsDir.filePath(QStringLiteral("nosc"));
    QDir().mkpath(modDir);
    writeLoaderFile(modDir + QStringLiteral("/nosc.wasm"), b.build());
    const QJsonArray displays{QJsonObject{{QStringLiteral("kind"), QStringLiteral("nosc")}, {QStringLiteral("hologram"), false}}};
    writeLoaderManifest(modDir, QStringLiteral("nosc"), {QStringLiteral("lights"), QStringLiteral("panels")}, QString(), QString(), QStringLiteral("nosc.wasm"), displays);

    EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
    QStringList logs;
    Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
    loader.start(modsDir);
    CHECK(loader.running() == QStringList{QStringLiteral("nosc")});

    const float eye[3] = {0.f, 0.f, 0.f};
    draw::CollectedLight lights[4] = {};
    CHECK(loader.lights()->collectForShip(1, eye, true, lights, 4) == 1u);

    ship::Design design;
    design.id = 1;
    design.parts = 1;
    ship::Face f;
    f.part = 1;
    f.tag.kind = QStringLiteral("nosc");
    for (int i = 0; i < 16; i += 5)
        f.toShip[i] = 1;
    f.widthFt = 4;
    f.heightFt = 2;
    design.faces.append(f);
    const double idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    loader.shown(1, design, {}, idMat, 1.0);

    CHECK(loader.running().isEmpty());
    CHECK(loader.lights()->collectForShip(1, eye, true, lights, 4) == 0u);
    CHECK(!logs.contains(QStringLiteral("nosc: stop-called")));
    CHECK(logs.join(QLatin1Char('\n')).contains(QStringLiteral("osm_mod_scratch refused")));
    loader.stop();
}

namespace {

QString kitModsBuildDir()
{
    const QByteArray env = qgetenv("MODS_REPO");
    const QString repo = env.isEmpty() ? check::repo() : QString::fromLocal8Bit(env);
    return QDir(repo).filePath(QStringLiteral("build/mods"));
}

QString nativeBinaryExt()
{
#ifdef _WIN32
    return QStringLiteral("dll");
#else
    return QStringLiteral("so");
#endif
}

QByteArray readAllBytes(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

bool copyKitModUnsigned(const QString& srcDir, const QString& dstDir)
{
    QDir src(srcDir);
    if (!src.exists(QStringLiteral("mod.json")))
        return false;
    QDir().mkpath(dstDir);
    for (const QFileInfo& fi : src.entryInfoList(QDir::Files | QDir::NoDotAndDotDot)) {
        if (fi.fileName() == QStringLiteral("mod.sig"))
            continue;
        const QString target = dstDir + QLatin1Char('/') + fi.fileName();
        QFile::remove(target);
        if (!QFile::copy(fi.absoluteFilePath(), target))
            return false;
    }
    return true;
}

std::string fmtNum3(double v)
{
    if (std::isnan(v))
        return "nan";
    if (std::isinf(v))
        return v > 0 ? "inf" : "-inf";
    const double r = std::floor(std::fabs(v) * 1000.0 + 0.5);
    char out[64];
    std::snprintf(out, sizeof(out), "%s%.0f.%03d", (v < 0.0 && r != 0.0) ? "-" : "", std::floor(r / 1000.0), int(std::fmod(r, 1000.0)));
    return out;
}

std::string fmtColor8(uint32_t v)
{
    char out[16];
    std::snprintf(out, sizeof(out), "%08x", unsigned(v));
    return out;
}

std::string fmtList(const float* v, size_t count)
{
    std::string out = "[";
    for (size_t i = 0; i < count; ++i)
        out += (i ? " " : "") + fmtNum3(v[i]);
    return out + "]";
}

std::string fmtQuoted(const char* s)
{
    std::string out = "\"";
    for (const char* p = s ? s : ""; *p; ++p) {
        if (*p == '"' || *p == '\\')
            out += '\\';
        out += *p;
    }
    return out + "\"";
}

struct BenchCity
{
    struct Deck { uint32_t id; double e, n, half, alt; };
    uint32_t kind = 2; // ringworld
    double radius = 2818897.64;
    double base = 40.0;
    double hill = 12.0;
    OsmCityInfo city = {};
    OsmWorldFrame wf = {};
    std::vector<OsmBuildingInfo> buildings;
    std::vector<OsmRoadSegment> roads;
    std::vector<OsmFenceSegment> fences;
    std::vector<Deck> decks;
    float eyePos[3] = {};
    float eyeLook[3] = {1.f, 0.f, 0.f};

    void basis(double e, double n, double east[3], double north[3], double up[3]) const
    {
        (void)n;
        const double a = e / radius;
        up[0] = -std::sin(a); up[1] = 0.0; up[2] = std::cos(a);
        east[0] = std::cos(a); east[1] = 0.0; east[2] = std::sin(a);
        north[0] = 0.0; north[1] = 1.0; north[2] = 0.0;
    }

    void place(double e, double n, double alt, float out[3]) const
    {
        const double a = e / radius;
        const double h = radius - alt;
        out[0] = float(std::sin(a) * h);
        out[1] = float(n);
        out[2] = float(radius - std::cos(a) * h);
    }

    void flat(const float p[3], double& e, double& n) const
    {
        e = radius * std::atan2(double(p[0]), radius - double(p[2]));
        n = double(p[1]);
    }

    double ground(double e, double n) const
    {
        return base + hill * std::sin(e / 260.0) * std::cos(n / 310.0);
    }

    void addBuilding(uint32_t industry, double e, double n, double alt, double turn, double hx, double hy, double hz,
                     uint32_t plat = 0, bool door = true)
    {
        OsmBuildingInfo b = {};
        b.handle = uint32_t(buildings.size()) * 7u + 101u;
        b.industry_type = industry;
        b.capitol_id = 7u;
        b.platform_id = plat;
        b.design_loaded = 1u;
        b.residents = 10u;
        double ea[3], no[3], up[3];
        float o[3];
        basis(e, n, ea, no, up);
        place(e, n, alt, o);
        const double c = std::cos(turn);
        const double s = std::sin(turn);
        for (int k = 0; k < 3; ++k) {
            b.transform[k * 4] = float(ea[k] * c + no[k] * s);
            b.transform[k * 4 + 1] = float(-ea[k] * s + no[k] * c);
            b.transform[k * 4 + 2] = float(up[k]);
            b.transform[k * 4 + 3] = o[k];
            if (door)
                b.entrances[0][k] = float(o[k] - b.transform[k * 4 + 1] * hy);
        }
        b.hull_min[0] = float(-hx); b.hull_min[1] = float(-hy); b.hull_min[2] = 0.f;
        b.hull_max[0] = float(hx);  b.hull_max[1] = float(hy);  b.hull_max[2] = float(hz);
        std::memcpy(b.site_min, b.hull_min, sizeof(b.site_min));
        std::memcpy(b.site_max, b.hull_max, sizeof(b.site_max));
        b.entrance_count = door ? 1u : 0u;
        buildings.push_back(b);
    }

    void addRoad(double e0, double n0, double e1, double n1, float width)
    {
        const int k = std::max(1, int(std::ceil(std::hypot(e1 - e0, n1 - n0) / 150.0)));
        for (int i = 0; i < k; ++i) {
            OsmRoadSegment r = {};
            r.road_type = 20u;
            r.width_ft = width;
            for (int end = 0; end < 2; ++end) {
                const double t = double(i + end) / double(k);
                const double e = e0 + (e1 - e0) * t;
                const double n = n0 + (n1 - n0) * t;
                place(e, n, ground(e, n), end ? r.end_xyz : r.start_xyz);
            }
            roads.push_back(r);
        }
    }

    void buildBigCity()
    {
        wf = {};
        wf.size = sizeof(wf);
        wf.world_id = 42u;
        wf.world_kind = kind;
        wf.radius_ft = float(radius);
        wf.sun_phase = 0.5f;
        city = {};
        city.size = sizeof(city);
        city.settlement_kind = OSM_SETTLEMENT_CITY;
        city.capitol_id = 7u;
        city.empire_id = 1u;
        city.residents = 32000u;
        city.employed = 24000u;
        city.has_air = 1u;
        city.sun_level = 1.0f;
        city.sun_elev_rad = 0.8f;
        std::strcpy(city.name, "Benchville");
        std::strcpy(city.resident_species, "human");

        static const uint32_t kinds[16] = {20, 22, 105, 104, 75, 22, 121, 20, 124, 103, 21, 102, 100, 120, 88, 22};
        uint32_t k = 0;
        for (int x = -6; x <= 6; ++x)
            addRoad(x * 200.0, -1000.0, x * 200.0, 1000.0, 24.f);
        for (int y = -5; y <= 5; ++y)
            addRoad(-1200.0, y * 200.0, 1200.0, y * 200.0, 24.f);
        for (int x = -6; x < 6; ++x) {
            for (int y = -5; y < 5; ++y) {
                const double e = x * 200.0 + 100.0;
                const double n = y * 200.0 + 100.0;
                if ((x == 0 && y == 0) || (x == -2 && y == 1)) {
                    addBuilding(x == 0 ? 1u : 114u, e, n, ground(e, n) - 1.0, 0.0, 70.0, 70.0, 4.0, 0u, false);
                } else if (x == 3 && y == 2) {
                    const double alt = ground(e, n) + 180.0;
                    addBuilding(36u, e, n, alt - 10.0, 0.0, 80.0, 80.0, 10.0, 900u, false);
                    decks.push_back({900u, e, n, 80.0, alt});
                    addBuilding(105u, e, n + 30.0, alt, 0.0, 20.0, 16.0, 25.0, 900u, true);
                } else if (x == -4 && y == -2) {
                    const double alt = ground(e, n) + 260.0;
                    addBuilding(36u, e, n, alt - 10.0, 0.0, 90.0, 90.0, 10.0, 901u, false);
                    decks.push_back({901u, e, n, 90.0, alt});
                } else {
                    const double tall = 30.0 + double((k * 37u) % 9u) * 30.0;
                    const double turn = 0.2 * double(k % 3u);
                    addBuilding(kinds[k++ % 16u], e - 40.0, n, ground(e - 40.0, n), turn, 28.0, 34.0, tall);
                    if (k % 3u)
                        addBuilding(kinds[k++ % 16u], e + 42.0, n + 5.0, ground(e + 42.0, n + 5.0), 0.0, 26.0, 30.0, tall * 0.6);
                }
            }
        }
        place(0.0, 0.0, ground(0.0, 0.0) + 6.0, eyePos);
    }

    uint32_t sample(const float at[3], float refAlt, OsmSurfaceSample* out) const
    {
        if (!out)
            return 0u;
        double e = 0.0, n = 0.0;
        flat(at, e, n);
        double alt = ground(e, n);
        OsmSurfaceSample s = {};
        s.size = sizeof(s);
        s.has_surface = 1u;
        s.surface_kind = OSM_SURFACE_TERRAIN;
        for (const Deck& d : decks) {
            if (std::fabs(e - d.e) <= d.half && std::fabs(n - d.n) <= d.half && std::fabs(d.alt - refAlt) < std::fabs(alt - refAlt)) {
                alt = d.alt;
                s.surface_kind = OSM_SURFACE_PLATFORM;
                s.platform_id = d.id;
            }
        }
        s.alt_msl = float(alt);
        place(e, n, alt, s.surface_xyz);
        double ea[3], no[3], up[3];
        basis(e, n, ea, no, up);
        for (int k = 0; k < 3; ++k) {
            s.normal[k] = float(up[k]);
            s.east[k] = float(ea[k]);
            s.north[k] = float(no[k]);
            s.up[k] = float(up[k]);
        }
        *out = s;
        return 1u;
    }
};

struct KitHostState
{
    bool recordTrace = false;
    std::vector<std::string> trace;
    QString densityOpt = QStringLiteral("crowded");
    OsmShipState shipState = {};
    std::vector<OsmSystem> systems;
    std::vector<OsmStation> stations;
    std::vector<OsmContact> contacts;
    std::vector<float> hullTris; // 9 floats per triangle
    std::vector<OsmWalkRoom> walkRooms;
    std::vector<OsmRosterEntry> roster;
    float eye[3] = {0.f, 0.f, 6.f};
    BenchCity city;
    uint32_t nextArch = 1u;
    uint32_t nextClip = 1u;
    uint32_t lastActorsSubmitted = 0u;
    uint32_t maxActorsSubmitted = 0u;
    uint32_t totalActorSubmits = 0u;
    uint32_t whereCalls = 0u;

    void populateShip()
    {
        shipState = {};
        shipState.size = sizeof(shipState);
        shipState.has = OSM_HAS_ALERT | OSM_HAS_ON | OSM_HAS_STRUCTURE | OSM_HAS_WORST_SYSTEM | OSM_HAS_FUEL |
                        OSM_HAS_CAPACITOR | OSM_HAS_SHIELDS | OSM_HAS_SENSOR_RANGE | OSM_HAS_SPEED | OSM_HAS_NAME |
                        OSM_HAS_DESIGN | OSM_HAS_ATTITUDE | OSM_HAS_VELOCITY | OSM_HAS_ALTITUDE | OSM_HAS_FTL |
                        OSM_HAS_TARGET | OSM_HAS_WEAPONS | OSM_HAS_UNITS | OSM_HAS_PLACE | OSM_HAS_CREW_META;
        shipState.alert = OSM_YELLOW;
        shipState.on = OSM_POWER_PLANT | OSM_LIFE_SUPPORT | OSM_SENSORS | OSM_SHIELDS;
        shipState.fitted = shipState.on | OSM_FTL;
        shipState.structure = 0.87f;
        shipState.worst_system = 0.62f;
        shipState.fuel = 0.74f;
        shipState.capacitor = 0.81f;
        for (int i = 0; i < 6; ++i)
            shipState.shields[i] = 0.75f + 0.04f * float(i);
        shipState.sensor_range_ft = 20000.f;
        shipState.speed_fps = 145.f;
        std::strcpy(shipState.name, "USS Parity");
        std::strcpy(shipState.design, "Parity Cruiser");
        shipState.forward[1] = 1.f;
        shipState.up[2] = 1.f;
        shipState.velocity_fps[1] = 145.f;
        shipState.altitude_ft = 12000.f;
        shipState.ftl_state = OSM_FTL_CHARGING;
        shipState.ftl_charge = 0.45f;
        shipState.ftl_power_need = 120.f;
        std::strcpy(shipState.ftl_dest, "Sol");
        shipState.target_id = 500u;
        shipState.target_range_ft = 4200.f;
        shipState.target_shield_avg = 0.55f;
        shipState.target_stance = 2u;
        shipState.bays_total = 4u;
        shipState.bays_ready = 3u;
        shipState.turrets_total = 6u;
        shipState.turrets_ready = 5u;
        shipState.incoming_missiles = 1u;
        shipState.capacitor_units = 810.f;
        shipState.capacitor_most = 1000.f;
        shipState.shield_units = 4800.f;
        shipState.shield_units_working = 4200.f;
        shipState.crew_capacity = 24u;
        shipState.empire_id = 1u;
        std::strcpy(shipState.dominant_species, "human");
        std::strcpy(shipState.place, "Sol System");

        systems.clear();
        for (uint32_t i = 0; i < 12; ++i) {
            OsmSystem sys = {};
            sys.kind = (i % 6u) + 1u;
            sys.part = i + 1u;
            sys.placed = 1u;
            sys.left = 0.6f + 0.03f * float(i);
            sys.at[0] = float(i) * 3.f - 15.f;
            sys.at[1] = float(i % 4u) * 5.f - 7.f;
            sys.at[2] = 2.f;
            sys.on = 1u;
            std::snprintf(sys.name, sizeof(sys.name), "Sys%u", i);
            systems.push_back(sys);
        }
        stations.clear();
        for (uint32_t i = 0; i < 6; ++i) {
            OsmStation st = {};
            st.part = 100u + i;
            st.kind = (i % 4u) + 1u;
            st.who = (i < 2u) ? 1u : 0u;
            st.at[0] = float(i) * 4.f - 10.f;
            st.at[2] = 1.f;
            stations.push_back(st);
        }
        contacts.clear();
        for (uint32_t i = 0; i < 10; ++i) {
            OsmContact c = {};
            c.id = 500u + i;
            c.kind = (i % 3u) + 1u;
            c.stance = (i % 3u);
            c.at[0] = float(i) * 800.f - 3600.f;
            c.at[1] = float((i * 3u) % 7u) * 900.f - 2500.f;
            c.at[2] = float(i % 5u) * 200.f - 400.f;
            std::snprintf(c.name, sizeof(c.name), "Contact%u", i);
            std::strcpy(c.line, "Ship");
            c.plane_ft = c.at[2];
            contacts.push_back(c);
        }
        hullTris.clear();
        for (int i = 0; i < 120; ++i) {
            const float x0 = float(i % 12) * 5.f - 30.f;
            const float y0 = float(i / 12) * 8.f - 40.f;
            const float z0 = float(i % 3) * 2.f;
            hullTris.insert(hullTris.end(), {x0, y0, z0, x0 + 4.f, y0, z0, x0 + 2.f, y0 + 6.f, z0 + 1.f});
        }
        walkRooms.clear();
        OsmWalkRoom wr = {};
        wr.room_id = 1u;
        std::strcpy(wr.name, "Bridge");
        wr.room_type = 1u;
        wr.gravity_type = 1u;
        wr.gravity_up[2] = 1.f;
        wr.air = 1.0f;
        wr.light_state = 1u;
        wr.bbox_min[0] = -12.f; wr.bbox_min[1] = -12.f; wr.bbox_min[2] = 0.f;
        wr.bbox_max[0] = 12.f;  wr.bbox_max[1] = 12.f;  wr.bbox_max[2] = 10.f;
        walkRooms.push_back(wr);
    }

    static KitHostState* of(void* self) { return static_cast<KitHostState*>(self); }

    template <typename T>
    static uint32_t copyOut(const std::vector<T>& v, void* out, uint32_t stride, uint32_t most)
    {
        if (out && most) {
            const uint32_t n = std::min<uint32_t>(most, uint32_t(v.size()));
            const uint32_t bytes = std::min<uint32_t>(stride, uint32_t(sizeof(T)));
            for (uint32_t i = 0; i < n; ++i)
                std::memcpy(static_cast<uint8_t*>(out) + size_t(i) * stride, &v[i], bytes);
        }
        return uint32_t(v.size());
    }
};

OsmHost makeKitHost(KitHostState* s)
{
    OsmHost h = {};
    h.size = sizeof(OsmHost);
    h.version = OSM_API_VERSION;
    h.self = s;
    h.log = [](void* self, const char* text) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("log " + fmtQuoted(text));
    };
    h.aboard = [](void*, OsmDisplay) -> int { return 1; };
    h.viewer = [](void* self, OsmDisplay, float eye[3]) -> int {
        std::memcpy(eye, KitHostState::of(self)->eye, sizeof(float) * 3);
        return 1;
    };
    h.ship_state = [](void* self, OsmShip, OsmShipState* out) -> int {
        auto* st = KitHostState::of(self);
        if (!out || out->size < sizeof(uint32_t))
            return 0;
        const uint32_t n = std::min<uint32_t>(out->size, uint32_t(sizeof(OsmShipState)));
        std::memcpy(out, &st->shipState, n);
        out->size = n;
        return 1;
    };
    h.systems = [](void* self, OsmShip, OsmSystem* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->systems, out, stride, most);
    };
    h.stations = [](void* self, OsmShip, OsmStation* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->stations, out, stride, most);
    };
    h.contacts = [](void* self, OsmShip, OsmContact* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->contacts, out, stride, most);
    };
    h.contacts_source = [](void*, OsmShip) -> uint32_t { return 2u; };
    h.ship_triangles = [](void* self, OsmShip, uint32_t first, float* xyz, uint32_t most) -> uint32_t {
        const auto& tris = KitHostState::of(self)->hullTris;
        const uint32_t all = uint32_t(tris.size() / 9u);
        if (xyz && most) {
            const uint32_t n = first >= all ? 0u : std::min<uint32_t>(most, all - first);
            if (n)
                std::memcpy(xyz, tris.data() + size_t(first) * 9u, size_t(n) * 9u * sizeof(float));
        }
        return all;
    };
    h.option = [](void* self, const char* id, char* out, uint32_t most) -> int {
        auto* st = KitHostState::of(self);
        if (id && std::strcmp(id, "density") == 0) {
            if (out && most)
                std::snprintf(out, most, "%s", st->densityOpt.toUtf8().constData());
            return 1;
        }
        if (out && most)
            out[0] = '\0';
        return 0;
    };
    h.pace = [](void* self, OsmDisplay d, uint32_t hz) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("pace " + std::to_string(d) + " " + std::to_string(hz));
    };
    h.panel_begin = [](void* self, OsmDisplay d, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_begin " + std::to_string(d) + " " + fmtColor8(c));
    };
    h.panel_rect = [](void* self, float x, float y, float w, float h, float r, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_rect " + fmtNum3(x) + " " + fmtNum3(y) + " " + fmtNum3(w) + " " + fmtNum3(h) + " " + fmtNum3(r) + " " + fmtColor8(c));
    };
    h.panel_line = [](void* self, float x1, float y1, float x2, float y2, float w, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_line " + fmtNum3(x1) + " " + fmtNum3(y1) + " " + fmtNum3(x2) + " " + fmtNum3(y2) + " " + fmtNum3(w) + " " + fmtColor8(c));
    };
    h.panel_shape = [](void* self, const float* xy, uint32_t pts, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_shape " + fmtList(xy, size_t(pts) * 2u) + " " + fmtColor8(c));
    };
    h.panel_text = [](void* self, float x, float y, float sz, uint32_t align, uint32_t c, const char* s) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_text " + fmtNum3(x) + " " + fmtNum3(y) + " " + fmtNum3(sz) + " " + std::to_string(align) + " " + fmtColor8(c) + " " + fmtQuoted(s));
    };
    h.panel_pixels = [](void* self, uint32_t w, uint32_t hh, const uint8_t* rgba) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace && rgba && w && hh) {
            const size_t nbytes = size_t(w) * size_t(hh) * 4u;
            const QByteArray digest = QCryptographicHash::hash(QByteArray::fromRawData(reinterpret_cast<const char*>(rgba), int(nbytes)), QCryptographicHash::Sha256).toHex();
            st->trace.push_back("panel_pixels " + std::to_string(w) + " " + std::to_string(hh) + " " + digest.toStdString());
        }
    };
    h.panel_end = [](void* self) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("panel_end");
    };
    h.scene_begin = [](void* self, OsmDisplay d) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_begin " + std::to_string(d));
    };
    h.scene_lines = [](void* self, const float* xyz, uint32_t pts, float w, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_lines " + fmtList(xyz, size_t(pts) * 3u) + " " + fmtNum3(w) + " " + fmtColor8(c));
    };
    h.scene_points = [](void* self, const float* xyz, uint32_t pts, float sz, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_points " + fmtList(xyz, size_t(pts) * 3u) + " " + fmtNum3(sz) + " " + fmtColor8(c));
    };
    h.scene_mesh = [](void* self, const float* xyz, uint32_t pts, const uint32_t* tris, uint32_t idx, uint32_t c) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace) {
            std::string t = "[";
            for (uint32_t i = 0; i < idx; ++i)
                t += (i ? " " : "") + std::to_string(tris[i]);
            st->trace.push_back("scene_mesh " + fmtList(xyz, size_t(pts) * 3u) + " " + t + "] " + fmtColor8(c));
        }
    };
    h.scene_text = [](void* self, float x, float y, float z, float sz, uint32_t align, uint32_t c, const char* s) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_text " + fmtNum3(x) + " " + fmtNum3(y) + " " + fmtNum3(z) + " " + fmtNum3(sz) + " " + std::to_string(align) + " " + fmtColor8(c) + " " + fmtQuoted(s));
    };
    h.scene_panel = [](void* self, const float c[3], const float r[3], const float u[3]) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_panel " + fmtList(c, 3) + " " + fmtList(r, 3) + " " + fmtList(u, 3));
    };
    h.scene_end = [](void* self) {
        auto* st = KitHostState::of(self);
        if (st->recordTrace)
            st->trace.push_back("scene_end");
    };
    h.where = [](void* self, OsmWhere* out) -> int {
        KitHostState::of(self)->whereCalls++;
        if (!out || out->size < sizeof(uint32_t))
            return 0;
        OsmWhere w = {};
        w.size = sizeof(w);
        w.at = 1u;
        w.aboard = 1u;
        w.breathable = 1u;
        w.night = 0u;
        const uint32_t n = std::min<uint32_t>(out->size, uint32_t(sizeof(w)));
        std::memcpy(out, &w, n);
        out->size = n;
        return 1;
    };
    h.ship_aboard = [](void*, OsmShip) -> int { return 1; };
    h.sound_playing = [](void*, uint32_t) -> int { return 0; };
    h.map_version = [](void*) -> uint32_t { return 1u; };
    h.archetype_from_species = [](void* self, const OsmArchetypeDesc*) -> OsmArchetype {
        return KitHostState::of(self)->nextArch++;
    };
    h.archetype_ready = [](void*, OsmArchetype a) -> uint32_t { return a ? 1u : 0u; };
    h.archetype_free = [](void*, OsmArchetype) {};
    h.clip_load = [](void* self, const char*, const char*) -> OsmClip {
        return KitHostState::of(self)->nextClip++;
    };
    h.actors_submit = [](void* self, uint32_t fk, uint32_t, const OsmActorInstance*, uint32_t, uint32_t count) -> uint32_t {
        auto* st = KitHostState::of(self);
        if (fk == OSM_FRAME_WORLD) {
            st->lastActorsSubmitted = count;
            if (count > st->maxActorsSubmitted)
                st->maxActorsSubmitted = count;
        }
        st->totalActorSubmits += count;
        return count;
    };
    h.ship_walk_rooms = [](void* self, OsmShip, OsmWalkRoom* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->walkRooms, out, stride, most);
    };
    h.ship_roster = [](void* self, OsmShip, OsmRosterEntry* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->roster, out, stride, most);
    };
    h.city_info = [](void* self, OsmCityInfo* out) -> uint32_t {
        const auto& c = KitHostState::of(self)->city.city;
        if (!out || out->size < sizeof(uint32_t))
            return 0u;
        const uint32_t n = std::min<uint32_t>(out->size, uint32_t(sizeof(c)));
        std::memcpy(out, &c, n);
        out->size = n;
        return 1u;
    };
    h.city_buildings = [](void* self, OsmBuildingInfo* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->city.buildings, out, stride, most);
    };
    h.world_roads = [](void* self, OsmRoadSegment* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->city.roads, out, stride, most);
    };
    h.city_fences = [](void* self, OsmFenceSegment* out, uint32_t stride, uint32_t most) {
        return KitHostState::copyOut(KitHostState::of(self)->city.fences, out, stride, most);
    };
    h.world_surface_sample = [](void* self, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
        return KitHostState::of(self)->city.sample(at, ref, out);
    };
    h.world_frame = [](void* self, OsmWorldFrame* out) -> uint32_t {
        const auto& wf = KitHostState::of(self)->city.wf;
        if (!out || out->size < sizeof(uint32_t))
            return 0u;
        const uint32_t n = std::min<uint32_t>(out->size, uint32_t(sizeof(wf)));
        std::memcpy(out, &wf, n);
        out->size = n;
        return 1u;
    };
    h.player_view = [](void* self, OsmPlayerView* out) -> uint32_t {
        auto* st = KitHostState::of(self);
        if (!out || out->size < sizeof(uint32_t))
            return 0u;
        OsmPlayerView pv = {};
        pv.size = sizeof(pv);
        pv.parent_kind = OSM_FRAME_WORLD;
        std::memcpy(pv.pos, st->city.eyePos, sizeof(pv.pos));
        std::memcpy(pv.eye, st->city.eyePos, sizeof(pv.eye));
        std::memcpy(pv.look, st->city.eyeLook, sizeof(pv.look));
        const uint32_t n = std::min<uint32_t>(out->size, uint32_t(sizeof(pv)));
        std::memcpy(out, &pv, n);
        out->size = n;
        return 1u;
    };
    return h;
}

struct BenchStats
{
    double mean = 0.0;
    double p99 = 0.0;
    double max = 0.0;
};

BenchStats computeBenchStats(std::vector<double> samplesMs)
{
    BenchStats s;
    if (samplesMs.empty())
        return s;
    double sum = 0.0;
    for (double x : samplesMs)
        sum += x;
    s.mean = sum / double(samplesMs.size());
    std::sort(samplesMs.begin(), samplesMs.end());
    const size_t idx = std::min(samplesMs.size() - 1, size_t(std::ceil(0.99 * double(samplesMs.size()))) - 1);
    s.p99 = samplesMs[idx];
    s.max = samplesMs.back();
    return s;
}

OsmDisplayInfo makeDisplayInfo(const char* kind, OsmShip ship, bool holo)
{
    OsmDisplayInfo info = {};
    info.size = sizeof(info);
    info.ship = ship;
    info.width_ft = 6.f;
    info.height_ft = 4.f;
    info.px_w = 512u;
    info.px_h = 340u;
    info.hologram = holo ? 1u : 0u;
    info.scale_100 = 100u;
    std::snprintf(info.kind, sizeof(info.kind), "%s", kind);
    return info;
}

} // namespace

TEST(wasm_real_kit_mods_load_and_run)
{
    const QDir kitDir(kitModsBuildDir());
    struct KitSpec { const char* id; const char* wasm; bool hasDisplays; };
    const KitSpec specs[] = {
        {"displays", "displays.wasm", true},
        {"announcer", "announcer.wasm", false},
        {"part-fx", "part-fx.wasm", false},
        {"immersion", "immersion.wasm", false},
        {"immersive-npcs", "immersivenpcs.wasm", false},
    };
    int present = 0;
    for (const KitSpec& spec : specs) {
        const QString src = kitDir.filePath(QString::fromLatin1(spec.id));
        if (QFile::exists(src + QLatin1Char('/') + QString::fromLatin1(spec.wasm)))
            ++present;
    }
    if (present == 0) {
        std::printf("  [skip] no built kit .wasm mods in %s\n", kitDir.path().toUtf8().constData());
        return;
    }
    CHECK(present == 5);

    for (const KitSpec& spec : specs) {
        const QString id = QString::fromLatin1(spec.id);
        const QString src = kitDir.filePath(id);
        const QString wasmPath = src + QLatin1Char('/') + QString::fromLatin1(spec.wasm);
        if (!QFile::exists(wasmPath)) {
            std::printf("  [missing] %s\n", wasmPath.toUtf8().constData());
            CHECK(false);
            continue;
        }

        // 1. Direct WasmMod load + entrypoints (verifies zero WASI imports, 256 KiB stack, osm_where, zero traps).
        KitHostState st;
        st.populateShip();
        st.city.buildBigCity();
        const OsmHost host = makeKitHost(&st);
        QString err;
        auto mod = WasmMod::load(readAllBytes(wasmPath), &host, &err);
        CHECK(mod != nullptr);
        if (!mod) {
            std::printf("  [fail] WasmMod::load(%s): %s\n", spec.wasm, err.toUtf8().constData());
            continue;
        }
        CHECK(mod->start(&err));
        if (spec.hasDisplays) {
            const OsmDisplayInfo di = makeDisplayInfo("status", 1u, false);
            CHECK(mod->displayOpen(1u, &di, &err));
            CHECK(mod->displayDraw(1u, 1.0, &err));
            CHECK(mod->displayClose(1u, &err));
        }
        if (mod->hasShipDraw())
            CHECK(mod->shipDraw(1u, 1.0, &err));
        if (mod->hasWorldTick())
            CHECK(mod->worldTick(1.0, &err));
        if (mod->hasBuildingDraw())
            CHECK(mod->buildingDraw(101u, 1.0, &err));
        if (id == QStringLiteral("immersive-npcs"))
            CHECK(st.whereCalls > 0u);
        mod->stop();
        if (!err.isEmpty())
            std::printf("  [err] %s: %s\n", spec.wasm, err.toUtf8().constData());

        // 2. Full Loader integration: selects [wasm], stays running with zero faults.
        QTemporaryDir tmp;
        const QDir modsDir(tmp.path() + QStringLiteral("/mods"));
        const QString dst = modsDir.filePath(id);
        CHECK(copyKitModUnsigned(src, dst));
        writeLoaderFile(tmp.path() + QStringLiteral("/mods.json"), QByteArray("{\"on\":[\"displays\",\"announcer\",\"part-fx\",\"immersion\",\"immersive-npcs\"]}"));
        EnvGuard guard("DRYDOCK_PREFER_NATIVE", nullptr);
        QStringList logs;
        Loader loader(noGameForWasmLoader(), QDir(tmp.path()), [&](const QString& line) { logs << line; });
        loader.start(modsDir);
        const QString allLogs = logs.join(QLatin1Char('\n'));
        CHECK(loader.running() == QStringList{id});
        CHECK(allLogs.contains(QStringLiteral("[wasm]")));
        CHECK(!allLogs.contains(QStringLiteral("timed out")));
        CHECK(!allLogs.contains(QStringLiteral("doesn't run")));
        CHECK(!allLogs.contains(QStringLiteral("overflow")));
        if (spec.hasDisplays) {
            ship::Design design;
            design.id = 1;
            design.parts = 1;
            ship::Face f;
            f.part = 1;
            f.tag.kind = QStringLiteral("status");
            for (int i = 0; i < 16; i += 5)
                f.toShip[i] = 1;
            f.widthFt = 6;
            f.heightFt = 4;
            design.faces.append(f);
            const double idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            loader.shown(1, design, {}, idMat, 1.0);
        } else {
            loader.shipDraw(1, 1.0, true, false);
            loader.worldTick(1.0);
            loader.buildingDraw(101, 1.0);
        }
        CHECK(loader.running() == QStringList{id});
        std::printf("  [kit wasm ok] %s (%s)\n", spec.id, mod->engineMode());
        loader.stop();
    }
}

TEST(wasm_displays_parity_with_native)
{
    const QDir dir(kitModsBuildDir() + QStringLiteral("/displays"));
    const QString wasmPath = dir.filePath(QStringLiteral("displays.wasm"));
    const QString nativePath = dir.filePath(QStringLiteral("displays.") + nativeBinaryExt());
    if (!QFile::exists(wasmPath) || !QFile::exists(nativePath)) {
        std::printf("  [skip] displays.wasm or native binary missing in %s\n", dir.path().toUtf8().constData());
        return;
    }

    struct DispCase { const char* kind; bool holo; };
    const DispCase cases[] = {
        {"status", false},
        {"tactical", false},
        {"nav", false},
        {"ftl", false},
        {"sensmap", true},
        {"damagemap", true},
        {"navmap", true},
    };
    const double times[] = {0.5, 1.5};

    KitHostState nativeState;
    nativeState.populateShip();
    nativeState.recordTrace = true;
    const OsmHost nativeHost = makeKitHost(&nativeState);
    QLibrary lib(nativePath);
    CHECK(lib.load());
    auto entry = reinterpret_cast<OsmModEntry>(lib.resolve("osm_mod_entry"));
    CHECK(entry != nullptr);
    OsmMod nativeMod = {};
    nativeMod.size = sizeof(nativeMod);
    const bool nativeLoaded = entry && entry(&nativeHost, &nativeMod);
    CHECK(nativeLoaded);
    if (nativeLoaded) {
        CHECK(nativeMod.start() != 0);
        uint32_t handle = 0;
        for (const DispCase& dc : cases) {
            const OsmDisplay d = ++handle;
            const OsmDisplayInfo info = makeDisplayInfo(dc.kind, 1u, dc.holo);
            nativeMod.display_open(d, &info);
            for (double t : times)
                nativeMod.display_draw(d, t);
            nativeMod.display_close(d);
        }
        nativeMod.stop();
    }
    lib.unload();

    KitHostState wasmState;
    wasmState.populateShip();
    wasmState.recordTrace = true;
    const OsmHost wasmHost = makeKitHost(&wasmState);
    QString err;
    auto wasmMod = WasmMod::load(readAllBytes(wasmPath), &wasmHost, &err);
    CHECK(wasmMod != nullptr);
    if (wasmMod) {
        CHECK(wasmMod->start(&err));
        uint32_t handle = 0;
        for (const DispCase& dc : cases) {
            const OsmDisplay d = ++handle;
            const OsmDisplayInfo info = makeDisplayInfo(dc.kind, 1u, dc.holo);
            CHECK(wasmMod->displayOpen(d, &info, &err));
            for (double t : times)
                CHECK(wasmMod->displayDraw(d, t, &err));
            CHECK(wasmMod->displayClose(d, &err));
        }
        wasmMod->stop();
    }

    CHECK(!nativeState.trace.empty());
    CHECK(nativeState.trace.size() == wasmState.trace.size());
    size_t diffs = 0;
    const size_t n = std::min(nativeState.trace.size(), wasmState.trace.size());
    for (size_t i = 0; i < n; ++i) {
        if (nativeState.trace[i] != wasmState.trace[i]) {
            if (diffs < 5) {
                std::printf("  [parity diff #%zu] native=%s | wasm=%s\n", i, nativeState.trace[i].c_str(), wasmState.trace[i].c_str());
            }
            ++diffs;
        }
    }
    CHECK(diffs == 0);
    std::printf("  [parity] displays.wasm vs native: %zu steps, %zu diffs\n", nativeState.trace.size(), diffs);
}

TEST(wasm_benchmark_displays_and_immersive_npcs)
{
    using Clock = std::chrono::steady_clock;
    constexpr int kWarmupDisp = 10;
    constexpr int kIters = 100;

    // 1. displays.wasm vs native display_draw (status panel + all-7 combined frame)
    {
        const QDir dir(kitModsBuildDir() + QStringLiteral("/displays"));
        const QString wasmPath = dir.filePath(QStringLiteral("displays.wasm"));
        const QString nativePath = dir.filePath(QStringLiteral("displays.") + nativeBinaryExt());
        if (QFile::exists(wasmPath) && QFile::exists(nativePath)) {
            struct DispCase { const char* kind; bool holo; };
            const DispCase cases[] = {
                {"status", false}, {"tactical", false}, {"nav", false}, {"ftl", false},
                {"sensmap", true}, {"damagemap", true}, {"navmap", true},
            };

            KitHostState ns;
            ns.populateShip();
            const OsmHost nh = makeKitHost(&ns);
            QLibrary lib(nativePath);
            CHECK(lib.load());
            auto entry = reinterpret_cast<OsmModEntry>(lib.resolve("osm_mod_entry"));
            CHECK(entry != nullptr);
            OsmMod nm = {};
            nm.size = sizeof(nm);
            std::vector<double> nStatusMs, nAll7Ms;
            const bool nativeStarted = entry && entry(&nh, &nm) && nm.start();
            CHECK(nativeStarted);
            if (nativeStarted) {
                for (uint32_t i = 0; i < 7; ++i) {
                    const OsmDisplayInfo info = makeDisplayInfo(cases[i].kind, 1u, cases[i].holo);
                    nm.display_open(i + 1u, &info);
                }
                for (int w = 0; w < kWarmupDisp; ++w)
                    for (uint32_t i = 0; i < 7; ++i)
                        nm.display_draw(i + 1u, 1.0 + w * 0.1);
                nStatusMs.reserve(kIters);
                nAll7Ms.reserve(kIters);
                for (int it = 0; it < kIters; ++it) {
                    const double t = 2.0 + it * 0.1;
                    const auto a0 = Clock::now();
                    nm.display_draw(1u, t);
                    const auto a1 = Clock::now();
                    for (uint32_t i = 1; i < 7; ++i)
                        nm.display_draw(i + 1u, t);
                    const auto a2 = Clock::now();
                    nStatusMs.push_back(std::chrono::duration<double, std::milli>(a1 - a0).count());
                    nAll7Ms.push_back(std::chrono::duration<double, std::milli>(a2 - a0).count());
                }
                for (uint32_t i = 0; i < 7; ++i)
                    nm.display_close(i + 1u);
                nm.stop();
            }
            lib.unload();

            KitHostState ws;
            ws.populateShip();
            const OsmHost wh = makeKitHost(&ws);
            QString err;
            auto wm = WasmMod::load(readAllBytes(wasmPath), &wh, &err);
            CHECK(wm != nullptr);
            std::vector<double> wStatusMs, wAll7Ms;
            bool ok = wm && wm->start(&err);
            CHECK(ok);
            if (ok) {
                for (uint32_t i = 0; i < 7; ++i) {
                    const OsmDisplayInfo info = makeDisplayInfo(cases[i].kind, 1u, cases[i].holo);
                    CHECK(wm->displayOpen(i + 1u, &info, &err));
                }
                for (int w = 0; w < kWarmupDisp; ++w)
                    for (uint32_t i = 0; i < 7; ++i)
                        CHECK(wm->displayDraw(i + 1u, 1.0 + w * 0.1, &err));
                wStatusMs.reserve(kIters);
                wAll7Ms.reserve(kIters);
                for (int it = 0; it < kIters; ++it) {
                    const double t = 2.0 + it * 0.1;
                    const auto a0 = Clock::now();
                    ok = wm->displayDraw(1u, t, &err);
                    const auto a1 = Clock::now();
                    for (uint32_t i = 1; i < 7 && ok; ++i)
                        ok = wm->displayDraw(i + 1u, t, &err);
                    const auto a2 = Clock::now();
                    CHECK(ok);
                    wStatusMs.push_back(std::chrono::duration<double, std::milli>(a1 - a0).count());
                    wAll7Ms.push_back(std::chrono::duration<double, std::milli>(a2 - a0).count());
                }
                for (uint32_t i = 0; i < 7; ++i)
                    wm->displayClose(i + 1u, &err);
                wm->stop();
            }

            const BenchStats nsSt = computeBenchStats(nStatusMs);
            const BenchStats wsSt = computeBenchStats(wStatusMs);
            const BenchStats nsAll = computeBenchStats(nAll7Ms);
            const BenchStats wsAll = computeBenchStats(wAll7Ms);
            std::printf("  [bench displays status] mode=%s native mean=%.4fms p99=%.4fms max=%.4fms | wasm mean=%.4fms p99=%.4fms max=%.4fms | ratio=%.2fx\n",
                        wm ? wm->engineMode() : "none",
                        nsSt.mean, nsSt.p99, nsSt.max, wsSt.mean, wsSt.p99, wsSt.max,
                        nsSt.mean > 0.0 ? wsSt.mean / nsSt.mean : 0.0);
            std::printf("  [bench displays all-7 ] mode=%s native mean=%.4fms p99=%.4fms max=%.4fms | wasm mean=%.4fms p99=%.4fms max=%.4fms | ratio=%.2fx\n",
                        wm ? wm->engineMode() : "none",
                        nsAll.mean, nsAll.p99, nsAll.max, wsAll.mean, wsAll.p99, wsAll.max,
                        nsAll.mean > 0.0 ? wsAll.mean / nsAll.mean : 0.0);
        } else {
            std::printf("  [skip] displays benchmark binaries missing\n");
        }
    }

    // 2. immersivenpcs.wasm vs native world_tick (large city crowd, density=crowded)
    {
        const QDir dir(kitModsBuildDir() + QStringLiteral("/immersive-npcs"));
        const QString wasmPath = dir.filePath(QStringLiteral("immersivenpcs.wasm"));
        const QString nativePath = dir.filePath(QStringLiteral("immersivenpcs.") + nativeBinaryExt());
        if (QFile::exists(wasmPath) && QFile::exists(nativePath)) {
            constexpr int kWarmupTicks = 240;

            KitHostState ns;
            ns.populateShip();
            ns.city.buildBigCity();
            const OsmHost nh = makeKitHost(&ns);
            QLibrary lib(nativePath);
            CHECK(lib.load());
            auto entry = reinterpret_cast<OsmModEntry>(lib.resolve("osm_mod_entry"));
            CHECK(entry != nullptr);
            OsmMod nm = {};
            nm.size = sizeof(nm);
            std::vector<double> nTickMs;
            double nNow = 10.0;
            const bool nativeStarted = entry && entry(&nh, &nm) && nm.start() && nm.world_tick;
            CHECK(nativeStarted);
            if (nativeStarted) {
                for (int w = 0; w < kWarmupTicks; ++w) {
                    nNow += 1.0 / 30.0;
                    nm.world_tick(nNow);
                }
                nTickMs.reserve(kIters);
                for (int it = 0; it < kIters; ++it) {
                    nNow += 1.0 / 60.0;
                    const auto a0 = Clock::now();
                    nm.world_tick(nNow);
                    const auto a1 = Clock::now();
                    nTickMs.push_back(std::chrono::duration<double, std::milli>(a1 - a0).count());
                }
                nm.stop();
            }
            lib.unload();

            KitHostState ws;
            ws.populateShip();
            ws.city.buildBigCity();
            const OsmHost wh = makeKitHost(&ws);
            QString err;
            auto wm = WasmMod::load(readAllBytes(wasmPath), &wh, &err);
            CHECK(wm != nullptr);
            std::vector<double> wTickMs;
            double wNow = 10.0;
            bool ok = wm && wm->start(&err) && wm->hasWorldTick();
            CHECK(ok);
            int wasmWarmDone = 0;
            if (ok) {
                for (int w = 0; w < kWarmupTicks && ok; ++w) {
                    wNow += 1.0 / 30.0;
                    ok = wm->worldTick(wNow, &err);
                    ++wasmWarmDone;
                }
                if (!ok)
                    std::printf("  [bench immersive-npcs] warmup failed at tick %d: %s\n", wasmWarmDone, err.toUtf8().constData());
                CHECK(ok);
                wTickMs.reserve(kIters);
                for (int it = 0; it < kIters && ok; ++it) {
                    wNow += 1.0 / 60.0;
                    const auto a0 = Clock::now();
                    ok = wm->worldTick(wNow, &err);
                    const auto a1 = Clock::now();
                    if (!ok)
                        std::printf("  [bench immersive-npcs] tick %d failed: %s\n", it, err.toUtf8().constData());
                    CHECK(ok);
                    wTickMs.push_back(std::chrono::duration<double, std::milli>(a1 - a0).count());
                }
                wm->stop();
            }

            const BenchStats nSt = computeBenchStats(nTickMs);
            const BenchStats wSt = computeBenchStats(wTickMs);
            std::printf("  [bench immersive-npcs] mode=%s buildings=%zu roads=%zu actors(native=%u,wasm=%u) | native mean=%.4fms p99=%.4fms max=%.4fms | wasm mean=%.4fms p99=%.4fms max=%.4fms | ratio=%.2fx\n",
                        wm ? wm->engineMode() : "none",
                        ns.city.buildings.size(), ns.city.roads.size(),
                        ns.maxActorsSubmitted, ws.maxActorsSubmitted,
                        nSt.mean, nSt.p99, nSt.max, wSt.mean, wSt.p99, wSt.max,
                        nSt.mean > 0.0 ? wSt.mean / nSt.mean : 0.0);
        } else {
            std::printf("  [skip] immersive-npcs benchmark binaries missing\n");
        }
    }
}
