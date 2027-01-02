// SPDX-License-Identifier: MIT
#include "wasm_mod.h"

#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QWaitCondition>

#include <wasmtime.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <vector>

namespace mods {

namespace {

constexpr size_t kDefaultStackSize = 256u * 1024u;
constexpr int kEpochTickMs = 10;
std::atomic<uint64_t> g_epochCount{0};

void setErr(QString* errOut, const QString& msg)
{
    if (errOut)
        *errOut = msg;
}

QString takeErrorMsg(wasmtime_error_t* err)
{
    if (!err)
        return QStringLiteral("unknown error");
    wasm_name_t msg = WASM_EMPTY_VEC;
    wasmtime_error_message(err, &msg);
    wasmtime_error_delete(err);
    int len = int(msg.size);
    while (len > 0 && msg.data && msg.data[len - 1] == '\0')
        --len;
    const QString out = msg.data ? QString::fromUtf8(msg.data, len) : QStringLiteral("unknown error");
    wasm_name_delete(&msg);
    return out;
}

QString takeTrapMsg(wasm_trap_t* trap, bool* outInterrupted = nullptr)
{
    if (outInterrupted)
        *outInterrupted = false;
    if (!trap)
        return QStringLiteral("unknown trap");
    wasmtime_trap_code_t code = 0;
    if (wasmtime_trap_code(trap, &code) && code == WASMTIME_TRAP_CODE_INTERRUPT) {
        if (outInterrupted)
            *outInterrupted = true;
        wasm_trap_delete(trap);
        return QStringLiteral("interrupted");
    }
    wasm_name_t msg = WASM_EMPTY_VEC;
    wasm_trap_message(trap, &msg);
    wasm_trap_delete(trap);
    int len = int(msg.size);
    while (len > 0 && msg.data && msg.data[len - 1] == '\0')
        --len;
    const QString out = msg.data ? QString::fromUtf8(msg.data, len) : QStringLiteral("unknown trap");
    wasm_name_delete(&msg);
    return out;
}

bool nameEquals(const wasm_name_t* n, const char* lit)
{
    if (!n || !lit)
        return false;
    const size_t len = std::strlen(lit);
    return n->size == len && (len == 0 || (n->data && std::memcmp(n->data, lit, len) == 0));
}

QString nameToQString(const wasm_name_t* n)
{
    if (!n || !n->data || n->size == 0)
        return QStringLiteral("?");
    return QString::fromUtf8(n->data, int(n->size));
}

bool nameToCStr(const wasm_name_t* n, QByteArray* out)
{
    out->clear();
    if (!n || !n->data || n->size == 0)
        return false;
    if (std::memchr(n->data, '\0', n->size) != nullptr)
        return false;
    *out = QByteArray(n->data, int(n->size));
    return true;
}

qint64 monotonicMs()
{
    static QMutex lock;
    static QElapsedTimer clock;
    QMutexLocker guard(&lock);
    if (!clock.isValid())
        clock.start();
    return clock.elapsed();
}

uint64_t ticksForMs(int timeoutMs)
{
    const int clamped = std::max(1, timeoutMs);
    return uint64_t((clamped + kEpochTickMs - 1) / kEpochTickMs) + 1u;
}

bool readUleb32(const uint8_t* data, size_t size, size_t* pos, uint32_t* out)
{
    uint32_t result = 0;
    uint32_t shift = 0;
    for (int i = 0; i < 5; ++i) {
        if (*pos >= size)
            return false;
        const uint8_t b = data[(*pos)++];
        if (i == 4 && (b & 0xF0u) != 0)
            return false; // overflows uint32_t
        result |= uint32_t(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            *out = result;
            return true;
        }
        shift += 7u;
    }
    return false;
}

// Pre-load binary scan before Wasmtime parses or compiles the module:
// 1. Validates the WebAssembly binary magic and version 1 header.
// 2. Rejects WebAssembly section 8 (start) so instantiation never runs guest code automatically.
// 3. Rejects section 5 (memory) entries declaring > kMaxMemoryPages, shared, memory64, or custom page sizes.
bool rejectDisallowedWasmSections(const QByteArray& bytes, QString* errOut)
{
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.constData());
    const size_t size = size_t(bytes.size());
    if (size < 8) {
        setErr(errOut, QStringLiteral("truncated WASM header"));
        return false;
    }
    static const uint8_t kHeader[8] = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
    if (std::memcmp(data, kHeader, sizeof(kHeader)) != 0) {
        setErr(errOut, QStringLiteral("not a WebAssembly bytecode module"));
        return false;
    }
    size_t pos = 8;
    while (pos < size) {
        const uint8_t sectionId = data[pos++];
        uint32_t sectionLen = 0;
        if (!readUleb32(data, size, &pos, &sectionLen) || size_t(sectionLen) > size - pos) {
            setErr(errOut, QStringLiteral("malformed WASM section header"));
            return false;
        }
        const size_t secEnd = pos + size_t(sectionLen);
        if (sectionId == 8u) {
            setErr(errOut, QStringLiteral("WASM start section (section 8) is disallowed; use _initialize and osm_mod_start"));
            return false;
        }
        if (sectionId == 5u) {
            size_t p = pos;
            uint32_t memCount = 0;
            if (!readUleb32(data, secEnd, &p, &memCount)) {
                setErr(errOut, QStringLiteral("malformed WASM memory section"));
                return false;
            }
            for (uint32_t i = 0; i < memCount; ++i) {
                if (p >= secEnd) {
                    setErr(errOut, QStringLiteral("truncated WASM memory limits"));
                    return false;
                }
                const uint8_t flags = data[p++];
                if (flags & 0x02u) {
                    setErr(errOut, QStringLiteral("shared linear memory is not allowed"));
                    return false;
                }
                if (flags & ~0x01u) {
                    setErr(errOut, QStringLiteral("unsupported WASM memory limits flags"));
                    return false;
                }
                uint32_t initPages = 0;
                if (!readUleb32(data, secEnd, &p, &initPages)) {
                    setErr(errOut, QStringLiteral("malformed WASM memory initial size"));
                    return false;
                }
                if (initPages > WasmMod::kMaxMemoryPages) {
                    setErr(errOut, QStringLiteral("initial memory (%1 pages) exceeds 256 MiB cap (%2 pages)").arg(initPages).arg(WasmMod::kMaxMemoryPages));
                    return false;
                }
                if (flags & 0x01u) {
                    uint32_t maxPages = 0;
                    if (!readUleb32(data, secEnd, &p, &maxPages) || maxPages < initPages) {
                        setErr(errOut, QStringLiteral("malformed WASM memory maximum size"));
                        return false;
                    }
                }
            }
            if (p != secEnd) {
                setErr(errOut, QStringLiteral("trailing bytes in WASM memory section"));
                return false;
            }
        }
        pos = secEnd;
    }
    return true;
}

// Single reusable epoch ticker thread using Qt primitives (QMutex + QWaitCondition + QThread)
// to stay within Linux GLIBCXX_3.4.29. Sleeps idle at 0% CPU when no Wasm call is executing;
// ticks wasmtime_engine_increment_epoch() every kEpochTickMs while at least one call is active.
class EpochTicker final : public QThread
{
public:
    explicit EpochTicker(wasm_engine_t* engine) : m_engine(engine) {}

    void beginCall()
    {
        QMutexLocker lock(&m_lock);
        if (++m_activeCalls == 1)
            m_wake.wakeOne();
    }

    void endCall()
    {
        QMutexLocker lock(&m_lock);
        if (m_activeCalls > 0)
            --m_activeCalls;
    }

    void requestStop()
    {
        QMutexLocker lock(&m_lock);
        m_stop = true;
        m_wake.wakeOne();
    }

protected:
    void run() override
    {
        QMutexLocker lock(&m_lock);
        QElapsedTimer elapsed;
        elapsed.start();
        while (!m_stop) {
            if (m_activeCalls == 0) {
                m_wake.wait(&m_lock);
                elapsed.restart();
                continue;
            }
            const qint64 remain = qint64(kEpochTickMs) - elapsed.elapsed();
            if (remain > 0) {
                m_wake.wait(&m_lock, static_cast<unsigned long>(remain));
                continue;
            }
            elapsed.restart();
            if (!m_stop && m_activeCalls > 0 && m_engine) {
                wasmtime_engine_increment_epoch(m_engine);
                g_epochCount.fetch_add(1u, std::memory_order_release);
            }
        }
    }

private:
    wasm_engine_t* m_engine = nullptr;
    QMutex m_lock;
    QWaitCondition m_wake;
    int m_activeCalls = 0;
    bool m_stop = false;
};

struct ActiveCallGuard
{
    EpochTicker* ticker = nullptr;
    explicit ActiveCallGuard(EpochTicker* t) : ticker(t)
    {
        if (ticker)
            ticker->beginCall();
    }
    ~ActiveCallGuard()
    {
        if (ticker)
            ticker->endCall();
    }
};

QMutex g_runtimeLock;
int g_runtimeRefs = 0;
wasm_engine_t* g_engine = nullptr;
wasmtime_linker_t* g_linker = nullptr;
EpochTicker* g_ticker = nullptr;

bool acquireRuntime(QString* errOut)
{
    QMutexLocker lock(&g_runtimeLock);
    if (g_runtimeRefs == 0) {
        wasm_config_t* cfg = wasm_config_new();
        if (!cfg) {
            setErr(errOut, QStringLiteral("failed to allocate Wasmtime config"));
            return false;
        }
        wasmtime_config_epoch_interruption_set(cfg, true);
        wasmtime_config_max_wasm_stack_set(cfg, kDefaultStackSize);
#ifdef WASMTIME_FEATURE_CRANELIFT
        wasmtime_config_strategy_set(cfg, WASMTIME_STRATEGY_CRANELIFT);
        wasmtime_config_cranelift_opt_level_set(cfg, WASMTIME_OPT_LEVEL_SPEED);
#else
#error "Wasmtime Cranelift feature required"
#endif
#ifdef WASMTIME_FEATURE_PARALLEL_COMPILATION
        // Keep compilation single-threaded to avoid spawning a global Rayon pool in the game process.
        wasmtime_config_parallel_compilation_set(cfg, false);
#endif
#ifdef WASMTIME_FEATURE_THREADS
        wasmtime_config_wasm_threads_set(cfg, false);
#endif
#ifdef WASMTIME_FEATURE_GC
        wasmtime_config_wasm_reference_types_set(cfg, true);
        wasmtime_config_wasm_function_references_set(cfg, false);
        wasmtime_config_wasm_gc_set(cfg, false);
        wasmtime_config_wasm_exceptions_set(cfg, false);
#endif
        wasmtime_config_wasm_bulk_memory_set(cfg, true);
        wasmtime_config_shared_memory_set(cfg, false);
        wasmtime_config_wasm_memory64_set(cfg, false);
        wasmtime_config_wasm_multi_memory_set(cfg, false);
        wasmtime_config_wasm_custom_page_sizes_set(cfg, false);
        wasmtime_config_debug_info_set(cfg, false);
        // Disable OS signal/VEH trap handlers so Wasmtime traps never interact with CrashNote or game fault handlers.
        wasmtime_config_signals_based_traps_set(cfg, false);
        wasmtime_config_memory_may_move_set(cfg, false);
        wasmtime_config_memory_guard_size_set(cfg, 0);
        wasmtime_config_memory_reservation_set(cfg, WasmMod::kMaxMemoryBytes);
        wasmtime_config_memory_reservation_for_growth_set(cfg, 0);

        wasm_engine_t* engine = wasm_engine_new_with_config(cfg);
        if (!engine) {
            setErr(errOut, QStringLiteral("failed to initialize Wasmtime engine"));
            return false;
        }
        wasmtime_linker_t* linker = wasmtime_linker_new(engine);
        if (!linker) {
            wasm_engine_delete(engine);
            setErr(errOut, QStringLiteral("failed to create Wasmtime linker"));
            return false;
        }
        wasmtime_linker_allow_shadowing(linker, false);
        if (!defineOsmImports(linker, errOut)) {
            wasmtime_linker_delete(linker);
            wasm_engine_delete(engine);
            return false;
        }
        g_engine = engine;
        g_linker = linker;
        g_ticker = new EpochTicker(g_engine);
        g_ticker->start();
    }
    ++g_runtimeRefs;
    return true;
}

void releaseRuntime()
{
    QMutexLocker lock(&g_runtimeLock);
    if (g_runtimeRefs <= 0)
        return;
    --g_runtimeRefs;
    if (g_runtimeRefs == 0) {
        if (g_ticker) {
            g_ticker->requestStop();
            g_ticker->wait();
            delete g_ticker;
            g_ticker = nullptr;
        }
        if (g_linker) {
            wasmtime_linker_delete(g_linker);
            g_linker = nullptr;
        }
        if (g_engine) {
            wasm_engine_delete(g_engine);
            g_engine = nullptr;
        }
    }
}

struct RuntimeGuard
{
    bool held = false;
    ~RuntimeGuard()
    {
        if (held)
            releaseRuntime();
    }
};

struct FuncSig
{
    const char* name;
    std::vector<wasm_valkind_t> params;
    std::vector<wasm_valkind_t> results;
};

bool checkFuncSignature(const wasm_functype_t* ft, const FuncSig& expected, QString* errOut)
{
    if (!ft) {
        setErr(errOut, QStringLiteral("export %1 has no function type").arg(QLatin1String(expected.name)));
        return false;
    }
    const wasm_valtype_vec_t* params = wasm_functype_params(ft);
    const wasm_valtype_vec_t* results = wasm_functype_results(ft);
    if (!params || !results || params->size != expected.params.size() || results->size != expected.results.size()) {
        setErr(errOut, QStringLiteral("export %1 has wrong signature arity").arg(QLatin1String(expected.name)));
        return false;
    }
    for (size_t i = 0; i < params->size; ++i) {
        if (wasm_valtype_kind(params->data[i]) != expected.params[i]) {
            setErr(errOut, QStringLiteral("export %1 has wrong parameter type at index %2").arg(QLatin1String(expected.name)).arg(i));
            return false;
        }
    }
    for (size_t i = 0; i < results->size; ++i) {
        if (wasm_valtype_kind(results->data[i]) != expected.results[i]) {
            setErr(errOut, QStringLiteral("export %1 has wrong result type at index %2").arg(QLatin1String(expected.name)).arg(i));
            return false;
        }
    }
    return true;
}

wasmtime_val_t i32Val(uint32_t v)
{
    wasmtime_val_t out = {};
    out.kind = WASMTIME_I32;
    out.of.i32 = static_cast<int32_t>(v);
    return out;
}

wasmtime_val_t f64Val(double v)
{
    wasmtime_val_t out = {};
    out.kind = WASMTIME_F64;
    out.of.f64 = v;
    return out;
}

} // namespace

struct WasmMod::Impl
{
    WasmBridgeCtx bridgeCtx;
    wasmtime_memory_t memory = {};
    wasmtime_module_t* module = nullptr;
    wasmtime_store_t* store = nullptr;
    wasmtime_context_t* ctx = nullptr;
    wasmtime_instance_t inst = {};
    bool holdsRuntime = false;
    bool initialized = false;
    bool stopped = false;
    bool faulted = false;
    const char* mode = "cranelift-jit";

    bool hasInit = false;
    bool hasScratch = false;
    bool hasStart = false;
    bool hasStop = false;
    bool hasDisplayOpen = false;
    bool hasDisplayClose = false;
    bool hasDisplayDraw = false;
    bool hasEvent = false;
    bool hasShipDraw = false;
    bool hasWorldTick = false;
    bool hasBuildingDraw = false;

    wasmtime_func_t fnInit = {};
    wasmtime_func_t fnScratch = {};
    wasmtime_func_t fnStart = {};
    wasmtime_func_t fnStop = {};
    wasmtime_func_t fnDisplayOpen = {};
    wasmtime_func_t fnDisplayClose = {};
    wasmtime_func_t fnDisplayDraw = {};
    wasmtime_func_t fnEvent = {};
    wasmtime_func_t fnShipDraw = {};
    wasmtime_func_t fnWorldTick = {};
    wasmtime_func_t fnBuildingDraw = {};

    ~Impl()
    {
        bridgeCtx.memoryPtr = nullptr;
        if (store) {
            wasmtime_store_delete(store);
            store = nullptr;
            ctx = nullptr;
        }
        if (module) {
            wasmtime_module_delete(module);
            module = nullptr;
        }
        if (holdsRuntime) {
            releaseRuntime();
            holdsRuntime = false;
        }
    }

    int remainingBudgetMs(qint64 deadlineMs, const char* callName, QString* errOut)
    {
        const qint64 remain = deadlineMs - monotonicMs();
        if (remain <= 0) {
            faulted = true;
            setErr(errOut, QStringLiteral("%1 timed out before call").arg(QLatin1String(callName)));
            return 0;
        }
        return int(std::min<qint64>(remain, std::numeric_limits<int>::max()));
    }

    bool callFunc(bool present, const wasmtime_func_t* fn, const wasmtime_val_t* args, size_t nargs,
                  wasmtime_val_t* results, size_t nresults, int timeoutMs, const char* callName, QString* errOut)
    {
        if (faulted) {
            setErr(errOut, QStringLiteral("%1 skipped: module previously faulted or timed out").arg(QLatin1String(callName)));
            return false;
        }
        if (timeoutMs <= 0) {
            faulted = true;
            setErr(errOut, QStringLiteral("%1 timed out before call").arg(QLatin1String(callName)));
            return false;
        }
        if (!present || !fn || !ctx) {
            setErr(errOut, QStringLiteral("%1 missing function handle").arg(QLatin1String(callName)));
            return false;
        }

        EpochTicker* ticker = nullptr;
        {
            QMutexLocker lock(&g_runtimeLock);
            ticker = g_ticker;
        }
        const uint64_t budgetTicks = ticksForMs(timeoutMs);
        bridgeCtx.inCall = true;
        bridgeCtx.guestTicksLeft = budgetTicks;
        bridgeCtx.lastResumeEpoch = currentWasmEpoch();
        bridgeCtx.hostTicksCredited = 0;
        wasmtime_context_set_epoch_deadline(ctx, budgetTicks);
        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* err = nullptr;
        {
            ActiveCallGuard callGuard(ticker);
            err = wasmtime_func_call(ctx, fn, args, nargs, results, nresults, &trap);
        }
        bridgeCtx.inCall = false;
        if (err) {
            faulted = true;
            setErr(errOut, QStringLiteral("%1 failed: %2").arg(QLatin1String(callName), takeErrorMsg(err)));
            return false;
        }
        if (trap) {
            faulted = true;
            bool interrupted = false;
            const QString msg = takeTrapMsg(trap, &interrupted);
            if (interrupted)
                setErr(errOut, QStringLiteral("%1 timed out after %2 ms").arg(QLatin1String(callName)).arg(timeoutMs));
            else
                setErr(errOut, QStringLiteral("%1 trapped: %2").arg(QLatin1String(callName), msg));
            return false;
        }
        return true;
    }

    template <class T>
    bool pushStructToScratch(const T* value, qint64 deadlineMs, const char* callName, uint32_t* outPtr, QString* errOut)
    {
        *outPtr = 0;
        if (!value) {
            faulted = true;
            setErr(errOut, QStringLiteral("%1 received null input struct").arg(QLatin1String(callName)));
            return false;
        }
        const int remain = remainingBudgetMs(deadlineMs, "osm_mod_scratch", errOut);
        if (remain <= 0)
            return false;
        const wasmtime_val_t args[1] = {i32Val(uint32_t(sizeof(T)))};
        wasmtime_val_t res[1] = {};
        if (!callFunc(hasScratch, &fnScratch, args, 1, res, 1, remain, "osm_mod_scratch", errOut))
            return false;
        if (res[0].kind != WASMTIME_I32) {
            faulted = true;
            setErr(errOut, QStringLiteral("osm_mod_scratch returned non-i32 result for %1").arg(QLatin1String(callName)));
            return false;
        }
        const uint32_t ptr = static_cast<uint32_t>(res[0].of.i32);
        if (ptr == 0) {
            faulted = true;
            setErr(errOut, QStringLiteral("osm_mod_scratch refused %1 bytes for %2").arg(sizeof(T)).arg(QLatin1String(callName)));
            return false;
        }
        const uint64_t memBytes = uint64_t(wasmtime_memory_data_size(ctx, &memory));
        if (memBytes > kMaxMemoryBytes) {
            faulted = true;
            setErr(errOut, QStringLiteral("module linear memory exceeds 256 MiB cap"));
            return false;
        }
        if (sizeof(T) > memBytes || uint64_t(ptr) > memBytes - sizeof(T)) {
            faulted = true;
            setErr(errOut, QStringLiteral("osm_mod_scratch returned out-of-bounds pointer for %1").arg(QLatin1String(callName)));
            return false;
        }
        uint8_t* base = wasmtime_memory_data(ctx, &memory);
        if (!base) {
            faulted = true;
            setErr(errOut, QStringLiteral("module linear memory base address is null"));
            return false;
        }
        T copy = *value;
        copy.size = uint32_t(sizeof(T));
        std::memcpy(base + ptr, &copy, sizeof(T));
        *outPtr = ptr;
        return true;
    }

    bool lookupFunc(const char* name, wasmtime_func_t* out)
    {
        wasmtime_extern_t ext = {};
        if (!wasmtime_instance_export_get(ctx, &inst, name, std::strlen(name), &ext))
            return false;
        if (ext.kind != WASMTIME_EXTERN_FUNC) {
            wasmtime_extern_delete(&ext);
            return false;
        }
        *out = ext.of.func;
        return true;
    }
};

uint64_t currentWasmEpoch()
{
    return g_epochCount.load(std::memory_order_acquire);
}

WasmMod::WasmMod(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

WasmMod::~WasmMod()
{
    stop();
}

std::unique_ptr<WasmMod> WasmMod::load(const QByteArray& wasmBytes, const OsmHost* host, QString* errOut, WasmOverFn reportOver)
{
    if (!host) {
        setErr(errOut, QStringLiteral("missing OsmHost table"));
        return nullptr;
    }
    if (wasmBytes.isEmpty()) {
        setErr(errOut, QStringLiteral("empty WASM module"));
        return nullptr;
    }
    if (!rejectDisallowedWasmSections(wasmBytes, errOut))
        return nullptr;

    if (!acquireRuntime(errOut))
        return nullptr;
    RuntimeGuard rtGuard{true};

    auto impl = std::make_unique<Impl>();
    impl->bridgeCtx.host = host;
    impl->bridgeCtx.reportOver = reportOver;
    impl->holdsRuntime = true;
    rtGuard.held = false; // ownership moved into impl

    wasmtime_error_t* err = wasmtime_module_new(
        g_engine,
        reinterpret_cast<const uint8_t*>(wasmBytes.constData()),
        size_t(wasmBytes.size()),
        &impl->module);
    if (err || !impl->module) {
        setErr(errOut, QStringLiteral("WASM load failed: %1").arg(takeErrorMsg(err)));
        return nullptr;
    }

    // Strict import allowlist: EVERY import must be a known function in module "osm".
    wasm_importtype_vec_t imports = WASM_EMPTY_VEC;
    wasmtime_module_imports(impl->module, &imports);
    for (size_t i = 0; i < imports.size; ++i) {
        const wasm_importtype_t* imp = imports.data[i];
        const wasm_name_t* modName = wasm_importtype_module(imp);
        const wasm_name_t* fieldName = wasm_importtype_name(imp);
        const wasm_externtype_t* et = wasm_importtype_type(imp);
        if (!nameEquals(modName, "osm")) {
            setErr(errOut, QStringLiteral("disallowed import module \"%1\" (%2)").arg(nameToQString(modName), nameToQString(fieldName)));
            wasm_importtype_vec_delete(&imports);
            return nullptr;
        }
        if (!et || wasm_externtype_kind(et) != WASM_EXTERN_FUNC) {
            setErr(errOut, QStringLiteral("disallowed non-function import osm.%1").arg(nameToQString(fieldName)));
            wasm_importtype_vec_delete(&imports);
            return nullptr;
        }
        QByteArray nameC;
        if (!nameToCStr(fieldName, &nameC) || !isKnownOsmImport(nameC.constData())) {
            setErr(errOut, QStringLiteral("unknown import osm.%1").arg(nameToQString(fieldName)));
            wasm_importtype_vec_delete(&imports);
            return nullptr;
        }
    }
    wasm_importtype_vec_delete(&imports);

    // Pre-check all import signatures against the linker before allocating store memory.
    wasmtime_instance_pre_t* pre = nullptr;
    err = wasmtime_linker_instantiate_pre(g_linker, impl->module, &pre);
    if (err || !pre) {
        setErr(errOut, QStringLiteral("WASM import link check failed: %1").arg(takeErrorMsg(err)));
        return nullptr;
    }

    // Strict export validation: reject auto-run init exports, require memory + 8 exports, check optional callback signatures.
    static const FuncSig kRequiredSigs[] = {
        {"_initialize", {}, {}},
        {"osm_mod_scratch", {WASM_I32}, {WASM_I32}},
        {"osm_mod_start", {}, {WASM_I32}},
        {"osm_mod_stop", {}, {}},
        {"osm_display_open", {WASM_I32, WASM_I32}, {}},
        {"osm_display_close", {WASM_I32}, {}},
        {"osm_display_draw", {WASM_I32, WASM_F64}, {}},
        {"osm_event", {WASM_I32, WASM_I32}, {}},
    };
    static const FuncSig kOptionalSigs[] = {
        {"osm_ship_draw", {WASM_I32, WASM_F64}, {}},
        {"osm_world_tick", {WASM_F64}, {}},
        {"osm_building_draw", {WASM_I32, WASM_F64}, {}},
    };
    constexpr size_t kReqCount = sizeof(kRequiredSigs) / sizeof(kRequiredSigs[0]);
    bool seenReq[kReqCount] = {};
    bool hasMemory = false;
    bool hasShipDraw = false;
    bool hasWorldTick = false;
    bool hasBuildingDraw = false;

    wasm_exporttype_vec_t exports = WASM_EMPTY_VEC;
    wasmtime_module_exports(impl->module, &exports);
    for (size_t i = 0; i < exports.size; ++i) {
        const wasm_exporttype_t* exp = exports.data[i];
        const wasm_name_t* name = wasm_exporttype_name(exp);
        const wasm_externtype_t* et = wasm_exporttype_type(exp);
        if (!name || !et)
            continue;
        if (nameEquals(name, "__post_instantiate") || nameEquals(name, "__wasm_call_ctors")) {
            setErr(errOut, QStringLiteral("disallowed auto-run export %1; invoke constructors from _initialize").arg(nameToQString(name)));
            wasm_exporttype_vec_delete(&exports);
            wasmtime_instance_pre_delete(pre);
            return nullptr;
        }
        const wasm_externkind_t kind = wasm_externtype_kind(et);
        if (nameEquals(name, "memory")) {
            if (kind != WASM_EXTERN_MEMORY) {
                setErr(errOut, QStringLiteral("export \"memory\" is not a memory"));
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            const wasm_memorytype_t* mt = wasm_externtype_as_memorytype_const(et);
            if (!mt || wasmtime_memorytype_isshared(mt)) {
                setErr(errOut, QStringLiteral("shared linear memory is not allowed"));
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            if (wasmtime_memorytype_is64(mt) || wasmtime_memorytype_page_size(mt) != 65536u) {
                setErr(errOut, QStringLiteral("unsupported WASM memory type"));
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            const uint64_t initPages = wasmtime_memorytype_minimum(mt);
            if (initPages > kMaxMemoryPages) {
                setErr(errOut, QStringLiteral("initial memory (%1 pages) exceeds 256 MiB cap (%2 pages)").arg(initPages).arg(kMaxMemoryPages));
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            hasMemory = true;
            continue;
        }
        for (size_t r = 0; r < kReqCount; ++r) {
            if (nameEquals(name, kRequiredSigs[r].name)) {
                if (kind != WASM_EXTERN_FUNC) {
                    setErr(errOut, QStringLiteral("export %1 is not a function").arg(QLatin1String(kRequiredSigs[r].name)));
                    wasm_exporttype_vec_delete(&exports);
                    wasmtime_instance_pre_delete(pre);
                    return nullptr;
                }
                if (!checkFuncSignature(wasm_externtype_as_functype_const(et), kRequiredSigs[r], errOut)) {
                    wasm_exporttype_vec_delete(&exports);
                    wasmtime_instance_pre_delete(pre);
                    return nullptr;
                }
                seenReq[r] = true;
                break;
            }
        }
        if (nameEquals(name, kOptionalSigs[0].name)) {
            if (kind != WASM_EXTERN_FUNC || !checkFuncSignature(wasm_externtype_as_functype_const(et), kOptionalSigs[0], errOut)) {
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            hasShipDraw = true;
        } else if (nameEquals(name, kOptionalSigs[1].name)) {
            if (kind != WASM_EXTERN_FUNC || !checkFuncSignature(wasm_externtype_as_functype_const(et), kOptionalSigs[1], errOut)) {
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            hasWorldTick = true;
        } else if (nameEquals(name, kOptionalSigs[2].name)) {
            if (kind != WASM_EXTERN_FUNC || !checkFuncSignature(wasm_externtype_as_functype_const(et), kOptionalSigs[2], errOut)) {
                wasm_exporttype_vec_delete(&exports);
                wasmtime_instance_pre_delete(pre);
                return nullptr;
            }
            hasBuildingDraw = true;
        }
    }
    wasm_exporttype_vec_delete(&exports);

    if (!hasMemory) {
        setErr(errOut, QStringLiteral("missing exported memory"));
        wasmtime_instance_pre_delete(pre);
        return nullptr;
    }
    for (size_t r = 0; r < kReqCount; ++r) {
        if (!seenReq[r]) {
            setErr(errOut, QStringLiteral("missing required export %1").arg(QLatin1String(kRequiredSigs[r].name)));
            wasmtime_instance_pre_delete(pre);
            return nullptr;
        }
    }

    impl->store = wasmtime_store_new(g_engine, &impl->bridgeCtx, nullptr);
    if (!impl->store) {
        wasmtime_instance_pre_delete(pre);
        setErr(errOut, QStringLiteral("failed to create Wasmtime store"));
        return nullptr;
    }
    impl->ctx = wasmtime_store_context(impl->store);
    wasmtime_store_limiter(impl->store, int64_t(kMaxMemoryBytes), 10000, 1, 4, 1);

    EpochTicker* ticker = nullptr;
    {
        QMutexLocker lock(&g_runtimeLock);
        ticker = g_ticker;
    }
    wasmtime_context_set_epoch_deadline(impl->ctx, ticksForMs(kStartTimeoutMs));
    wasm_trap_t* trap = nullptr;
    {
        ActiveCallGuard callGuard(ticker);
        err = wasmtime_instance_pre_instantiate(pre, impl->ctx, &impl->inst, &trap);
    }
    wasmtime_instance_pre_delete(pre);
    if (err) {
        setErr(errOut, QStringLiteral("WASM instantiation failed: %1").arg(takeErrorMsg(err)));
        return nullptr;
    }
    if (trap) {
        bool interrupted = false;
        const QString msg = takeTrapMsg(trap, &interrupted);
        if (interrupted)
            setErr(errOut, QStringLiteral("WASM instantiation timed out after %1 ms").arg(kStartTimeoutMs));
        else
            setErr(errOut, QStringLiteral("WASM instantiation trapped: %1").arg(msg));
        return nullptr;
    }

    // Defense-in-depth: confirm exported default memory is <= 256 MiB (4096 * 64 KiB).
    wasmtime_extern_t memExt = {};
    const bool foundMem = wasmtime_instance_export_get(impl->ctx, &impl->inst, "memory", 6, &memExt);
    if (!foundMem || memExt.kind != WASMTIME_EXTERN_MEMORY) {
        if (foundMem)
            wasmtime_extern_delete(&memExt);
        setErr(errOut, QStringLiteral("missing exported memory instance"));
        return nullptr;
    }
    impl->memory = memExt.of.memory;
    const uint64_t memPageSize = wasmtime_memory_page_size(impl->ctx, &impl->memory);
    const uint64_t memPages = wasmtime_memory_size(impl->ctx, &impl->memory);
    const uint64_t memBytes = uint64_t(wasmtime_memory_data_size(impl->ctx, &impl->memory));
    if (memPageSize != 65536u || memPages > kMaxMemoryPages || memBytes > kMaxMemoryBytes) {
        setErr(errOut, QStringLiteral("WASM memory cap verification failed (page=%1 pages=%2 bytes=%3)")
                           .arg(memPageSize)
                           .arg(memPages)
                           .arg(memBytes));
        return nullptr;
    }
    impl->bridgeCtx.memoryPtr = &impl->memory;

    impl->hasInit = impl->lookupFunc("_initialize", &impl->fnInit);
    impl->hasScratch = impl->lookupFunc("osm_mod_scratch", &impl->fnScratch);
    impl->hasStart = impl->lookupFunc("osm_mod_start", &impl->fnStart);
    impl->hasStop = impl->lookupFunc("osm_mod_stop", &impl->fnStop);
    impl->hasDisplayOpen = impl->lookupFunc("osm_display_open", &impl->fnDisplayOpen);
    impl->hasDisplayClose = impl->lookupFunc("osm_display_close", &impl->fnDisplayClose);
    impl->hasDisplayDraw = impl->lookupFunc("osm_display_draw", &impl->fnDisplayDraw);
    impl->hasEvent = impl->lookupFunc("osm_event", &impl->fnEvent);
    if (hasShipDraw)
        impl->hasShipDraw = impl->lookupFunc("osm_ship_draw", &impl->fnShipDraw);
    if (hasWorldTick)
        impl->hasWorldTick = impl->lookupFunc("osm_world_tick", &impl->fnWorldTick);
    if (hasBuildingDraw)
        impl->hasBuildingDraw = impl->lookupFunc("osm_building_draw", &impl->fnBuildingDraw);

    impl->mode = "cranelift-jit";
    return std::unique_ptr<WasmMod>(new WasmMod(std::move(impl)));
}

bool WasmMod::start(QString* errOut)
{
    if (!m_impl || m_impl->stopped) {
        setErr(errOut, QStringLiteral("WASM module is stopped"));
        return false;
    }
    if (m_impl->initialized) {
        setErr(errOut, QStringLiteral("WASM module already started"));
        return false;
    }
    const qint64 deadline = monotonicMs() + kStartTimeoutMs;
    if (!m_impl->callFunc(m_impl->hasInit, &m_impl->fnInit, nullptr, 0, nullptr, 0, kStartTimeoutMs, "_initialize", errOut))
        return false;
    const int remain = m_impl->remainingBudgetMs(deadline, "osm_mod_start", errOut);
    if (remain <= 0)
        return false;
    wasmtime_val_t res[1] = {};
    if (!m_impl->callFunc(m_impl->hasStart, &m_impl->fnStart, nullptr, 0, res, 1, remain, "osm_mod_start", errOut))
        return false;
    if (res[0].kind != WASMTIME_I32 || res[0].of.i32 == 0) {
        m_impl->faulted = true;
        setErr(errOut, QStringLiteral("osm_mod_start returned 0"));
        return false;
    }
    m_impl->initialized = true;
    return true;
}

void WasmMod::stop()
{
    if (!m_impl || m_impl->stopped)
        return;
    m_impl->stopped = true;
    if (m_impl->initialized && !m_impl->faulted) {
        QString ignored;
        m_impl->callFunc(m_impl->hasStop, &m_impl->fnStop, nullptr, 0, nullptr, 0, kStopTimeoutMs, "osm_mod_stop", &ignored);
    }
}

void WasmMod::abandon()
{
    if (m_impl)
        m_impl->faulted = true;
}

bool WasmMod::displayOpen(OsmDisplay display, const OsmDisplayInfo* info, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized) {
        setErr(errOut, QStringLiteral("WASM module is not running"));
        return false;
    }
    const qint64 deadline = monotonicMs() + kCallTimeoutMs;
    uint32_t ptr = 0;
    if (!m_impl->pushStructToScratch(info, deadline, "osm_display_open", &ptr, errOut))
        return false;
    const int remain = m_impl->remainingBudgetMs(deadline, "osm_display_open", errOut);
    if (remain <= 0)
        return false;
    const wasmtime_val_t args[2] = {i32Val(display), i32Val(ptr)};
    return m_impl->callFunc(m_impl->hasDisplayOpen, &m_impl->fnDisplayOpen, args, 2, nullptr, 0, remain, "osm_display_open", errOut);
}

bool WasmMod::displayClose(OsmDisplay display, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized) {
        setErr(errOut, QStringLiteral("WASM module is not running"));
        return false;
    }
    const wasmtime_val_t args[1] = {i32Val(display)};
    return m_impl->callFunc(m_impl->hasDisplayClose, &m_impl->fnDisplayClose, args, 1, nullptr, 0, kCallTimeoutMs, "osm_display_close", errOut);
}

bool WasmMod::displayDraw(OsmDisplay display, double seconds, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized) {
        setErr(errOut, QStringLiteral("WASM module is not running"));
        return false;
    }
    const wasmtime_val_t args[2] = {i32Val(display), f64Val(seconds)};
    return m_impl->callFunc(m_impl->hasDisplayDraw, &m_impl->fnDisplayDraw, args, 2, nullptr, 0, kCallTimeoutMs, "osm_display_draw", errOut);
}

bool WasmMod::event(OsmShip ship, const OsmEvent* ev, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized) {
        setErr(errOut, QStringLiteral("WASM module is not running"));
        return false;
    }
    const qint64 deadline = monotonicMs() + kCallTimeoutMs;
    uint32_t ptr = 0;
    if (!m_impl->pushStructToScratch(ev, deadline, "osm_event", &ptr, errOut))
        return false;
    const int remain = m_impl->remainingBudgetMs(deadline, "osm_event", errOut);
    if (remain <= 0)
        return false;
    const wasmtime_val_t args[2] = {i32Val(ship), i32Val(ptr)};
    return m_impl->callFunc(m_impl->hasEvent, &m_impl->fnEvent, args, 2, nullptr, 0, remain, "osm_event", errOut);
}

bool WasmMod::hasShipDraw() const
{
    return m_impl && m_impl->hasShipDraw;
}

bool WasmMod::shipDraw(OsmShip ship, double seconds, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized || !m_impl->hasShipDraw) {
        setErr(errOut, QStringLiteral("osm_ship_draw not available"));
        return false;
    }
    const wasmtime_val_t args[2] = {i32Val(ship), f64Val(seconds)};
    return m_impl->callFunc(m_impl->hasShipDraw, &m_impl->fnShipDraw, args, 2, nullptr, 0, kCallTimeoutMs, "osm_ship_draw", errOut);
}

bool WasmMod::hasWorldTick() const
{
    return m_impl && m_impl->hasWorldTick;
}

bool WasmMod::worldTick(double seconds, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized || !m_impl->hasWorldTick) {
        setErr(errOut, QStringLiteral("osm_world_tick not available"));
        return false;
    }
    const wasmtime_val_t args[1] = {f64Val(seconds)};
    return m_impl->callFunc(m_impl->hasWorldTick, &m_impl->fnWorldTick, args, 1, nullptr, 0, kCallTimeoutMs, "osm_world_tick", errOut);
}

bool WasmMod::hasBuildingDraw() const
{
    return m_impl && m_impl->hasBuildingDraw;
}

bool WasmMod::buildingDraw(OsmBuilding building, double seconds, QString* errOut)
{
    if (!m_impl || m_impl->stopped || !m_impl->initialized || !m_impl->hasBuildingDraw) {
        setErr(errOut, QStringLiteral("osm_building_draw not available"));
        return false;
    }
    const wasmtime_val_t args[2] = {i32Val(building), f64Val(seconds)};
    return m_impl->callFunc(m_impl->hasBuildingDraw, &m_impl->fnBuildingDraw, args, 2, nullptr, 0, kCallTimeoutMs, "osm_building_draw", errOut);
}

const char* WasmMod::engineMode() const
{
    return m_impl ? m_impl->mode : "cranelift-jit";
}

} // namespace mods
