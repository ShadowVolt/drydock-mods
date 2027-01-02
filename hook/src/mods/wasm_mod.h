// SPDX-License-Identifier: MIT
// Embedded WebAssembly mod instance (Wasmtime Cranelift JIT sandbox, 256 MiB cap, epoch timeout, 103 API 1.3 host imports).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <memory>

struct wasmtime_linker;

namespace mods {

using WasmOverFn = void (*)(void* hostSelf, uint32_t kind, const char* call, const char* limit);

struct WasmBridgeCtx
{
    const OsmHost* host = nullptr;
    WasmOverFn reportOver = nullptr; // optional: Host::reportWasmOver so limits respect may()/in*() and share m_said dedupe
    void* memoryPtr = nullptr; // opaque pointer to cached wasmtime_memory_t owned by WasmMod::Impl
    uint32_t overLoggedMask = 0; // bitmask so bridge limit messages log once per module instance when reportOver is null
    bool inCall = false;
    uint64_t guestTicksLeft = 0;
    uint64_t lastResumeEpoch = 0;
    uint64_t hostTicksCredited = 0;
};

// Monotonic epoch tick counter advanced alongside Wasmtime's engine epoch (10 ms/tick).
uint64_t currentWasmEpoch();

// Defined in wasm_bridge.cpp (single source of truth for all 103 API 1.3 "osm" host imports).
bool defineOsmImports(wasmtime_linker* linker, QString* errOut);
bool isKnownOsmImport(const char* name);

class WasmMod
{
public:
    static constexpr uint32_t kMaxMemoryPages = 4096u; // 256 MiB (4096 * 64 KiB)
    static constexpr uint64_t kMaxMemoryBytes = uint64_t(kMaxMemoryPages) * 65536ull;

    static constexpr int kStartTimeoutMs = 2000;
    static constexpr int kStopTimeoutMs = 500;
    static constexpr int kCallTimeoutMs = 1000;
    // Cap on host-call wait time excluded from a single callback's guest CPU budget (6000 * 10 ms = 60 s).
    static constexpr uint64_t kMaxHostWaitTicks = 6000u;

    ~WasmMod();
    WasmMod(const WasmMod&) = delete;
    WasmMod& operator=(const WasmMod&) = delete;

    static std::unique_ptr<WasmMod> load(const QByteArray& wasmBytes, const OsmHost* host, QString* errOut, WasmOverFn reportOver = nullptr);

    bool start(QString* errOut);
    void stop();
    // Marks the instance faulted so ~WasmMod() skips calling guest osm_mod_stop() during teardown.
    void abandon();
    bool displayOpen(OsmDisplay display, const OsmDisplayInfo* info, QString* errOut);
    bool displayClose(OsmDisplay display, QString* errOut);
    bool displayDraw(OsmDisplay display, double seconds, QString* errOut);
    bool event(OsmShip ship, const OsmEvent* ev, QString* errOut);

    bool hasShipDraw() const;
    bool shipDraw(OsmShip ship, double seconds, QString* errOut);
    bool hasWorldTick() const;
    bool worldTick(double seconds, QString* errOut);
    bool hasBuildingDraw() const;
    bool buildingDraw(OsmBuilding building, double seconds, QString* errOut);

    const char* engineMode() const;

private:
    struct Impl;
    explicit WasmMod(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace mods
