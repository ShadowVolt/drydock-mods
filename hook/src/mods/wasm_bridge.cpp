// SPDX-License-Identifier: MIT
// All 103 API 1.3 "osm" host imports for WasmMod, with 64-bit unsigned bounds checks,
// bounded C-string copies / strict NUL-terminated identifier reads, alignment-safe struct marshaling,
// and 48 B -> 80 B OsmMeshDesc unmarshaling with 200k-tri / 32 MiB pack budget guards.
#include "wasm_mod.h"

#include "modlimits.h"

#include <QByteArray>

#include <wasmtime.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace mods {

namespace {

static_assert(sizeof(OsmMeshDesc) == 80, "expected 64-bit OsmMeshDesc size of 80 bytes");
static_assert(sizeof(OsmDisplayInfo) == 172, "expected OsmDisplayInfo size of 172 bytes");
static_assert(sizeof(OsmEvent) == 48, "expected OsmEvent size of 48 bytes");

constexpr uint32_t kWasmMeshDescBytes = 48u;
constexpr uint32_t kMaxMeshTrianglesPerPack = 200000u;     // matches draw::Parts::kMaxTrianglesPerPack
constexpr uint64_t kMaxMeshPackBytes = 32ull * 1024ull * 1024ull; // matches draw::Parts::kMaxPackBytes
constexpr uint32_t kMaxActorsCopy = 8192u;
constexpr uint32_t kMaxParticlesChunk = 2048u;
constexpr uint32_t kMaxTriChunk = 4096u;
constexpr uint32_t kMaxRouteChunk = 4096u;

enum OverBit : uint32_t {
    kOverShapePoints = 1u << 0,
    kOverLargePicture = 1u << 1,
    kOverScenePoints = 1u << 2,
    kOverSceneIndices = 1u << 3,
};

struct GuestMem
{
    uint8_t* base = nullptr;
    uint64_t size = 0;
};

WasmBridgeCtx* ctxOf(wasmtime_caller_t* caller)
{
    wasmtime_context_t* ctx = caller ? wasmtime_caller_context(caller) : nullptr;
    return ctx ? static_cast<WasmBridgeCtx*>(wasmtime_context_get_data(ctx)) : nullptr;
}

const OsmHost* hostOf(wasmtime_caller_t* caller)
{
    WasmBridgeCtx* ctx = ctxOf(caller);
    return ctx ? ctx->host : nullptr;
}

enum OverKind : uint32_t {
    kOverKindPanel = 0u,
    kOverKindScene = 1u,
    kOverKindShipScene = 2u,
};

void logOverOnce(wasmtime_caller_t* caller, OverBit bit, uint32_t kind, const char* call, const char* limit)
{
    WasmBridgeCtx* ctx = ctxOf(caller);
    if (!ctx || !ctx->host)
        return;
    if (ctx->reportOver) {
        ctx->reportOver(ctx->host->self, kind, call, limit);
        return;
    }
    if (!ctx->host->log || (ctx->overLoggedMask & bit))
        return;
    ctx->overLoggedMask |= bit;
    QByteArray msg(limit);
    msg.append("; the rest is left out");
    ctx->host->log(ctx->host->self, msg.constData());
}

bool getGuestMem(wasmtime_caller_t* caller, GuestMem* out)
{
    if (!caller)
        return false;
    wasmtime_context_t* ctx = wasmtime_caller_context(caller);
    if (!ctx)
        return false;
    WasmBridgeCtx* bctx = static_cast<WasmBridgeCtx*>(wasmtime_context_get_data(ctx));
    wasmtime_memory_t localMem = {};
    const wasmtime_memory_t* mem = nullptr;
    if (bctx && bctx->memoryPtr) {
        mem = static_cast<const wasmtime_memory_t*>(bctx->memoryPtr);
    } else {
        wasmtime_extern_t ext = {};
        if (!wasmtime_caller_export_get(caller, "memory", 6, &ext))
            return false;
        if (ext.kind != WASMTIME_EXTERN_MEMORY) {
            wasmtime_extern_delete(&ext);
            return false;
        }
        localMem = ext.of.memory;
        mem = &localMem;
    }
    const uint64_t bytes = uint64_t(wasmtime_memory_data_size(ctx, mem));
    if (bytes > WasmMod::kMaxMemoryBytes)
        return false;
    uint8_t* base = wasmtime_memory_data(ctx, mem);
    if (!base && bytes > 0)
        return false;
    out->base = base;
    out->size = bytes;
    return true;
}

bool mulBytes(uint64_t a, uint64_t b, uint64_t* out)
{
    if (b != 0 && a > std::numeric_limits<uint64_t>::max() / b)
        return false;
    *out = a * b;
    return true;
}

bool addBytes(uint64_t a, uint64_t b, uint64_t* out)
{
    if (a > std::numeric_limits<uint64_t>::max() - b)
        return false;
    *out = a + b;
    return true;
}

uint8_t* guestSpan(const GuestMem& mem, uint32_t ptr, uint64_t bytes)
{
    if (bytes > mem.size)
        return nullptr;
    if (uint64_t(ptr) > mem.size - bytes)
        return nullptr;
    return mem.base + ptr;
}

uint8_t* guestNonNullSpan(const GuestMem& mem, uint32_t ptr, uint64_t bytes)
{
    if (ptr == 0 || bytes == 0)
        return nullptr;
    return guestSpan(mem, ptr, bytes);
}

// Copies display/log text strictly within [ptr, mem.size), truncating safely at maxCap or end of memory.
bool readGuestCString(const GuestMem& mem, uint32_t ptr, size_t maxCap, QByteArray* out)
{
    out->clear();
    if (ptr == 0 || uint64_t(ptr) >= mem.size)
        return false;
    const size_t avail = static_cast<size_t>(std::min<uint64_t>(maxCap, mem.size - uint64_t(ptr)));
    const uint8_t* start = mem.base + ptr;
    const void* nul = std::memchr(start, '\0', avail);
    size_t len = nul ? static_cast<size_t>(static_cast<const uint8_t*>(nul) - start) : avail;
    if (!nul && uint64_t(ptr) + len < mem.size) {
        while (len > 0 && (start[len] & 0xc0u) == 0x80u)
            --len;
    }
    *out = QByteArray(reinterpret_cast<const char*>(start), static_cast<int>(len));
    return true;
}

bool readOptionalGuestCString(const GuestMem& mem, uint32_t ptr, size_t maxCap, QByteArray* out, const char** outCStr)
{
    if (ptr == 0) {
        out->clear();
        *outCStr = nullptr;
        return true;
    }
    if (!readGuestCString(mem, ptr, maxCap, out))
        return false;
    *outCStr = out->constData();
    return true;
}

// Strict identifier/path/key reader: REQUIRES a NUL terminator strictly within [ptr, min(ptr+maxCap, mem.size)).
bool readGuestIdentifier(const GuestMem& mem, uint32_t ptr, size_t maxCap, QByteArray* out)
{
    out->clear();
    if (ptr == 0 || maxCap == 0 || uint64_t(ptr) >= mem.size)
        return false;
    const size_t avail = static_cast<size_t>(std::min<uint64_t>(maxCap, mem.size - uint64_t(ptr)));
    const uint8_t* start = mem.base + ptr;
    const void* nul = std::memchr(start, '\0', avail);
    if (!nul)
        return false;
    const size_t len = static_cast<size_t>(static_cast<const uint8_t*>(nul) - start);
    *out = QByteArray(reinterpret_cast<const char*>(start), static_cast<int>(len));
    return true;
}

bool readOptionalGuestIdentifier(const GuestMem& mem, uint32_t ptr, size_t maxCap, QByteArray* out, const char** outCStr)
{
    if (ptr == 0) {
        out->clear();
        *outCStr = nullptr;
        return true;
    }
    if (!readGuestIdentifier(mem, ptr, maxCap, out))
        return false;
    *outCStr = out->constData();
    return true;
}

void sanitizeUtf8Buffer(char* buf, size_t cap)
{
    if (!buf || cap == 0)
        return;
    const size_t maxBytes = cap - 1;
    size_t n = strnlen(buf, maxBytes);
    if (n > 0 && n == maxBytes && (uint8_t(buf[n - 1]) & 0x80u) != 0) {
        size_t i = n;
        while (i > 0 && (uint8_t(buf[i - 1]) & 0xc0u) == 0x80u)
            --i;
        if (i > 0) {
            const uint8_t lead = uint8_t(buf[i - 1]);
            size_t need = 1;
            if ((lead & 0xe0u) == 0xc0u) need = 2;
            else if ((lead & 0xf0u) == 0xe0u) need = 3;
            else if ((lead & 0xf8u) == 0xf0u) need = 4;
            if (i - 1 + need > maxBytes)
                n = i - 1;
        }
    }
    std::memset(buf + n, 0, cap - n);
}

template <class T> bool readStruct(const GuestMem& mem, uint32_t ptr, T* out)
{
    const uint8_t* p = guestNonNullSpan(mem, ptr, sizeof(T));
    if (!p)
        return false;
    std::memcpy(out, p, sizeof(T));
    return true;
}

template <class T> bool readSizedInputStruct(const GuestMem& mem, uint32_t ptr, T* out)
{
    const uint8_t* szPtr = guestNonNullSpan(mem, ptr, sizeof(uint32_t));
    if (!szPtr)
        return false;
    uint32_t guestSize = 0;
    std::memcpy(&guestSize, szPtr, sizeof(uint32_t));
    if (guestSize < sizeof(uint32_t))
        return false;
    const uint8_t* p = guestNonNullSpan(mem, ptr, guestSize);
    if (!p)
        return false;
    *out = {};
    const uint32_t copySize = std::min<uint32_t>(guestSize, uint32_t(sizeof(T)));
    std::memcpy(out, p, copySize);
    out->size = copySize;
    return true;
}

bool readFloats(const GuestMem& mem, uint32_t ptr, uint32_t count, std::vector<float>* out)
{
    uint64_t bytes = 0;
    if (!mulBytes(count, sizeof(float), &bytes))
        return false;
    const uint8_t* p = guestNonNullSpan(mem, ptr, bytes);
    if (!p)
        return false;
    out->resize(count);
    std::memcpy(out->data(), p, size_t(bytes));
    return true;
}

bool readU32s(const GuestMem& mem, uint32_t ptr, uint32_t count, std::vector<uint32_t>* out)
{
    uint64_t bytes = 0;
    if (!mulBytes(count, sizeof(uint32_t), &bytes))
        return false;
    const uint8_t* p = guestNonNullSpan(mem, ptr, bytes);
    if (!p)
        return false;
    out->resize(count);
    std::memcpy(out->data(), p, size_t(bytes));
    return true;
}

uint32_t readGuestU32(const uint8_t* p, size_t offset)
{
    uint32_t v = 0;
    std::memcpy(&v, p + offset, 4);
    return v;
}

float readGuestF32(const uint8_t* p, size_t offset)
{
    float v = 0.f;
    std::memcpy(&v, p + offset, 4);
    return v;
}

// Helper for sized output struct calls: int fn(void* self, [extra], T* out) / uint32_t fn(void* self, [extra], T* out).
template <class T, class Ret, class CallFn>
Ret callSizedOut(wasmtime_caller_t* execEnv, uint32_t outPtr, CallFn&& callFn)
{
    GuestMem mem;
    if (!getGuestMem(execEnv, &mem))
        return Ret(0);
    uint8_t* szPtr = guestNonNullSpan(mem, outPtr, sizeof(uint32_t));
    if (!szPtr)
        return Ret(0);
    uint32_t guestSize = 0;
    std::memcpy(&guestSize, szPtr, sizeof(uint32_t));
    if (guestSize < sizeof(uint32_t))
        return Ret(0);
    uint8_t* dst = guestNonNullSpan(mem, outPtr, guestSize);
    if (!dst)
        return Ret(0);
    T local = {};
    const uint32_t copySize = std::min<uint32_t>(guestSize, uint32_t(sizeof(T)));
    local.size = copySize;
    const Ret ret = callFn(&local);
    local.size = copySize;
    std::memcpy(dst, &local, copySize);
    return ret;
}

// Alignment-safe and overflow-safe batch output helper for all Osm*[] query calls.
// First queries total count with (nullptr, stride, 0) so maliciously huge `most` with tiny `stride`
// never allocates unbounded host memory.
template <class T, class CallFn>
uint32_t callStructBatch(wasmtime_caller_t* execEnv, uint32_t outPtr, uint32_t stride, uint32_t most, CallFn&& callFn,
                         uint32_t minStride = 1u, uint32_t* outWritten = nullptr)
{
    if (outWritten)
        *outWritten = 0;
    if (outPtr == 0)
        return most == 0 ? callFn(nullptr, stride, 0u) : 0u;
    if (most == 0)
        return callFn(nullptr, stride, 0u);
    if (stride < minStride)
        return 0u;
    GuestMem mem;
    if (!getGuestMem(execEnv, &mem))
        return 0u;
    uint64_t totalBytes = 0;
    if (!mulBytes(most, stride, &totalBytes))
        return 0u;
    uint8_t* dst = guestNonNullSpan(mem, outPtr, totalBytes);
    if (!dst)
        return 0u;
    const uint32_t total = callFn(nullptr, stride, 0u);
    const uint32_t copyN = std::min(total, most);
    if (copyN == 0)
        return total;
    std::vector<T> tmp(copyN);
    const uint32_t actual = callFn(tmp.data(), uint32_t(sizeof(T)), copyN);
    const uint32_t written = std::min(actual, copyN);
    const size_t elemBytes = std::min<size_t>(stride, sizeof(T));
    for (uint32_t i = 0; i < written; ++i)
        std::memcpy(dst + size_t(i) * size_t(stride), &tmp[i], elemBytes);
    if (outWritten)
        *outWritten = written;
    return actual;
}

// Batch output helper for char* fixed-stride string lists (byte-aligned, no alignment copy needed).
template <class CallFn>
uint32_t callStringBatch(wasmtime_caller_t* execEnv, uint32_t outPtr, uint32_t stride, uint32_t most, uint32_t minStride, CallFn&& callFn)
{
    if (outPtr == 0)
        return most == 0 ? callFn(nullptr, stride, 0u) : 0u;
    if (most == 0)
        return callFn(nullptr, stride, 0u);
    if (stride < minStride)
        return 0u;
    GuestMem mem;
    if (!getGuestMem(execEnv, &mem))
        return 0u;
    uint64_t totalBytes = 0;
    if (!mulBytes(most, stride, &totalBytes))
        return 0u;
    uint8_t* dst = guestNonNullSpan(mem, outPtr, totalBytes);
    if (!dst)
        return 0u;
    return callFn(reinterpret_cast<char*>(dst), stride, most);
}

void sanitizeTaggedPartGroups(wasmtime_caller_t* execEnv, uint32_t outPtr, uint32_t stride, uint32_t written)
{
    constexpr size_t kGroupOffset = offsetof(OsmTaggedPart, group);
    if (written == 0 || outPtr == 0 || stride <= kGroupOffset || stride >= sizeof(OsmTaggedPart))
        return;
    GuestMem mem;
    if (!getGuestMem(execEnv, &mem))
        return;
    uint64_t totalBytes = 0;
    if (!mulBytes(written, stride, &totalBytes))
        return;
    uint8_t* dst = guestNonNullSpan(mem, outPtr, totalBytes);
    if (!dst)
        return;
    const size_t groupCap = size_t(stride) - kGroupOffset;
    for (uint32_t i = 0; i < written; ++i)
        sanitizeUtf8Buffer(reinterpret_cast<char*>(dst + size_t(i) * size_t(stride) + kGroupOffset), groupCap);
}

// ================================================================ API 1.0 (25)

void b_log(wasmtime_caller_t* env, uint32_t textPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray text;
    if (!h || !h->log || !getGuestMem(env, &mem) || !readGuestCString(mem, textPtr, limits::kTextBytes, &text))
        return;
    h->log(h->self, text.constData());
}

int32_t b_aboard(wasmtime_caller_t* env, uint32_t display)
{
    const OsmHost* h = hostOf(env);
    return (h && h->aboard) ? h->aboard(h->self, display) : 0;
}

int32_t b_viewer(wasmtime_caller_t* env, uint32_t display, uint32_t eyePtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->viewer || !getGuestMem(env, &mem))
        return 0;
    uint8_t* dst = guestNonNullSpan(mem, eyePtr, 3u * sizeof(float));
    if (!dst)
        return 0;
    float eye[3] = {};
    const int32_t ok = h->viewer(h->self, display, eye);
    std::memcpy(dst, eye, sizeof(eye));
    return ok;
}

int32_t b_ship_state(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_state)
        return 0;
    return callSizedOut<OsmShipState, int32_t>(env, outPtr, [&](OsmShipState* out) {
        return h->ship_state(h->self, ship, out);
    });
}

uint32_t b_systems(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->systems)
        return 0;
    return callStructBatch<OsmSystem>(env, outPtr, stride, most, [&](OsmSystem* out, uint32_t st, uint32_t m) {
        return h->systems(h->self, ship, out, st, m);
    });
}

uint32_t b_stations(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->stations)
        return 0;
    return callStructBatch<OsmStation>(env, outPtr, stride, most, [&](OsmStation* out, uint32_t st, uint32_t m) {
        return h->stations(h->self, ship, out, st, m);
    });
}

uint32_t b_contacts(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->contacts)
        return 0;
    return callStructBatch<OsmContact>(env, outPtr, stride, most, [&](OsmContact* out, uint32_t st, uint32_t m) {
        return h->contacts(h->self, ship, out, st, m);
    });
}

uint32_t b_contacts_source(wasmtime_caller_t* env, uint32_t ship)
{
    const OsmHost* h = hostOf(env);
    return (h && h->contacts_source) ? h->contacts_source(h->self, ship) : 0;
}

uint32_t b_ship_triangles(wasmtime_caller_t* env, uint32_t ship, uint32_t first, uint32_t xyzPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_triangles)
        return 0;
    if (xyzPtr == 0 || most == 0)
        return h->ship_triangles(h->self, ship, first, nullptr, 0);
    GuestMem mem;
    if (!getGuestMem(env, &mem))
        return 0;
    uint64_t bytes = 0;
    if (!mulBytes(most, 9u * sizeof(float), &bytes))
        return 0;
    uint8_t* dst = guestNonNullSpan(mem, xyzPtr, bytes);
    if (!dst)
        return 0;
    uint32_t total = h->ship_triangles(h->self, ship, first, nullptr, 0);
    if (first >= total)
        return total;
    const uint32_t copyN = std::min(most, total - first);
    std::vector<float> tmp(size_t(std::min(copyN, kMaxTriChunk)) * 9u);
    uint32_t done = 0;
    while (done < copyN) {
        const uint32_t batch = std::min(copyN - done, kMaxTriChunk);
        total = h->ship_triangles(h->self, ship, first + done, tmp.data(), batch);
        if (total <= first + done)
            break;
        const uint32_t valid = std::min(batch, total - (first + done));
        std::memcpy(dst + size_t(done) * 36u, tmp.data(), size_t(valid) * 36u);
        done += valid;
        if (valid < batch)
            break;
    }
    return total;
}

int32_t b_option(wasmtime_caller_t* env, uint32_t idPtr, uint32_t outPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray id;
    if (!h || !h->option || !getGuestMem(env, &mem) || !readGuestIdentifier(mem, idPtr, 128, &id))
        return 0;
    if (outPtr == 0 || most == 0)
        return h->option(h->self, id.constData(), nullptr, 0);
    uint8_t* dst = guestNonNullSpan(mem, outPtr, most);
    if (!dst)
        return 0;
    return h->option(h->self, id.constData(), reinterpret_cast<char*>(dst), most);
}

void b_pace(wasmtime_caller_t* env, uint32_t display, uint32_t timesASecond)
{
    const OsmHost* h = hostOf(env);
    if (h && h->pace)
        h->pace(h->self, display, timesASecond);
}

void b_panel_begin(wasmtime_caller_t* env, uint32_t display, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    if (h && h->panel_begin)
        h->panel_begin(h->self, display, rgba);
}

void b_panel_rect(wasmtime_caller_t* env, float x, float y, float w, float high, float radius, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    if (h && h->panel_rect)
        h->panel_rect(h->self, x, y, w, high, radius, rgba);
}

void b_panel_line(wasmtime_caller_t* env, float x1, float y1, float x2, float y2, float width, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    if (h && h->panel_line)
        h->panel_line(h->self, x1, y1, x2, y2, width, rgba);
}

void b_panel_shape(wasmtime_caller_t* env, uint32_t xyPtr, uint32_t points, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->panel_shape || points < 3 || !getGuestMem(env, &mem))
        return;
    if (points > limits::kPoints) {
        logOverOnce(env, kOverShapePoints, kOverKindPanel, "osm_panel_shape", "a shape has more than 20,000 points");
        return;
    }
    uint64_t floatCount = 0;
    if (!mulBytes(points, 2, &floatCount))
        return;
    std::vector<float> xy;
    if (!readFloats(mem, xyPtr, uint32_t(floatCount), &xy))
        return;
    h->panel_shape(h->self, xy.data(), points, rgba);
}

void b_panel_text(wasmtime_caller_t* env, float x, float y, float size, uint32_t align, uint32_t rgba, uint32_t textPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray text;
    if (!h || !h->panel_text || !getGuestMem(env, &mem) || !readGuestCString(mem, textPtr, limits::kTextBytes, &text))
        return;
    h->panel_text(h->self, x, y, size, align, rgba, text.constData());
}

void b_panel_pixels(wasmtime_caller_t* env, uint32_t w, uint32_t high, uint32_t rgbaPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->panel_pixels || w == 0 || high == 0 || !getGuestMem(env, &mem))
        return;
    if (w > limits::kPixels || high > limits::kPixels) {
        logOverOnce(env, kOverLargePicture, kOverKindPanel, "osm_panel_pixels", "a finished picture is more than 2,048 pixels wide or high");
        return;
    }
    uint64_t px = 0, bytes = 0;
    if (!mulBytes(w, high, &px) || !mulBytes(px, 4, &bytes))
        return;
    const uint8_t* src = guestNonNullSpan(mem, rgbaPtr, bytes);
    if (!src)
        return;
    h->panel_pixels(h->self, w, high, src);
}

void b_panel_end(wasmtime_caller_t* env)
{
    const OsmHost* h = hostOf(env);
    if (h && h->panel_end)
        h->panel_end(h->self);
}

void b_scene_begin(wasmtime_caller_t* env, uint32_t display)
{
    const OsmHost* h = hostOf(env);
    if (h && h->scene_begin)
        h->scene_begin(h->self, display);
}

void b_scene_lines(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, float widthPx, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    points &= ~1u;
    if (!h || !h->scene_lines || points == 0 || !getGuestMem(env, &mem))
        return;
    const bool over = points > limits::kPoints;
    if (over)
        points = limits::kPoints & ~1u;
    std::vector<float> xyz;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz))
        return;
    if (over)
        logOverOnce(env, kOverScenePoints, kOverKindScene, "osm_scene_lines", "a scene has more than 20,000 points");
    h->scene_lines(h->self, xyz.data(), points, widthPx, rgba);
}

void b_scene_points(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, float sizePx, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->scene_points || points == 0 || !getGuestMem(env, &mem))
        return;
    const bool over = points > limits::kPoints;
    if (over)
        points = limits::kPoints;
    std::vector<float> xyz;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz))
        return;
    if (over)
        logOverOnce(env, kOverScenePoints, kOverKindScene, "osm_scene_points", "a scene has more than 20,000 points");
    h->scene_points(h->self, xyz.data(), points, sizePx, rgba);
}

void b_scene_mesh(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, uint32_t triPtr, uint32_t indices, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    indices -= indices % 3u;
    if (!h || !h->scene_mesh || points == 0 || indices == 0 || !getGuestMem(env, &mem))
        return;
    if (points > limits::kPoints) {
        logOverOnce(env, kOverScenePoints, kOverKindScene, "osm_scene_mesh", "a scene has more than 20,000 points");
        return;
    }
    if (indices > limits::kIndices) {
        logOverOnce(env, kOverSceneIndices, kOverKindScene, "osm_scene_mesh", "a scene has more than 40,000 triangles");
        return;
    }
    std::vector<float> xyz;
    std::vector<uint32_t> tri;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz) || !readU32s(mem, triPtr, indices, &tri))
        return;
    h->scene_mesh(h->self, xyz.data(), points, tri.data(), indices, rgba);
}

void b_scene_text(wasmtime_caller_t* env, float x, float y, float z, float sizeFt, uint32_t align, uint32_t rgba, uint32_t textPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray text;
    if (!h || !h->scene_text || !getGuestMem(env, &mem) || !readGuestCString(mem, textPtr, limits::kTextBytes, &text))
        return;
    h->scene_text(h->self, x, y, z, sizeFt, align, rgba, text.constData());
}

void b_scene_panel(wasmtime_caller_t* env, uint32_t cornerPtr, uint32_t rightPtr, uint32_t upPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->scene_panel || !getGuestMem(env, &mem))
        return;
    const uint8_t* cPtr = guestNonNullSpan(mem, cornerPtr, 12);
    const uint8_t* rPtr = guestNonNullSpan(mem, rightPtr, 12);
    const uint8_t* uPtr = guestNonNullSpan(mem, upPtr, 12);
    if (!cPtr || !rPtr || !uPtr)
        return;
    float corner[3], right[3], up[3];
    std::memcpy(corner, cPtr, 12);
    std::memcpy(right, rPtr, 12);
    std::memcpy(up, uPtr, 12);
    h->scene_panel(h->self, corner, right, up);
}

void b_scene_end(wasmtime_caller_t* env)
{
    const OsmHost* h = hostOf(env);
    if (h && h->scene_end)
        h->scene_end(h->self);
}

// ================================================================ API 1.1 (26)

void b_ship_pace(wasmtime_caller_t* env, uint32_t ship, uint32_t timesASecond)
{
    const OsmHost* h = hostOf(env);
    if (h && h->ship_pace)
        h->ship_pace(h->self, ship, timesASecond);
}

uint32_t b_sound_load(wasmtime_caller_t* env, uint32_t packIdPtr, uint32_t filePtr, uint32_t channel)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray packId, file;
    const char* packCStr = nullptr;
    if (!h || !h->sound_load || !getGuestMem(env, &mem))
        return 0;
    if (!readOptionalGuestIdentifier(mem, packIdPtr, 64, &packId, &packCStr) || !readGuestIdentifier(mem, filePtr, 256, &file))
        return 0;
    return h->sound_load(h->self, packCStr, file.constData(), channel);
}

uint32_t b_sound_play(wasmtime_caller_t* env, uint32_t sound, uint32_t ship, uint32_t atPtr, float gain, float pitch, uint32_t loop)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->sound_play || !getGuestMem(env, &mem))
        return 0;
    float atLocal[3] = {};
    const float* at = nullptr;
    if (atPtr != 0) {
        const uint8_t* p = guestNonNullSpan(mem, atPtr, 12);
        if (!p)
            return 0;
        std::memcpy(atLocal, p, 12);
        at = atLocal;
    }
    return h->sound_play(h->self, sound, ship, at, gain, pitch, loop);
}

void b_sound_stop(wasmtime_caller_t* env, uint32_t voice)
{
    const OsmHost* h = hostOf(env);
    if (h && h->sound_stop)
        h->sound_stop(h->self, voice);
}

void b_sound_set(wasmtime_caller_t* env, uint32_t voice, float gain, float pitch)
{
    const OsmHost* h = hostOf(env);
    if (h && h->sound_set)
        h->sound_set(h->self, voice, gain, pitch);
}

void b_sound_free(wasmtime_caller_t* env, uint32_t sound)
{
    const OsmHost* h = hostOf(env);
    if (h && h->sound_free)
        h->sound_free(h->self, sound);
}

void b_audio_mute_stock_alert(wasmtime_caller_t* env, uint32_t ship, uint32_t mask)
{
    const OsmHost* h = hostOf(env);
    if (h && h->audio_mute_stock_alert)
        h->audio_mute_stock_alert(h->self, ship, mask);
}

void b_particles_emit(wasmtime_caller_t* env, uint32_t ship, uint32_t listPtr, uint32_t count)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->particles_emit || count == 0 || !getGuestMem(env, &mem))
        return;
    uint64_t bytes = 0;
    if (!mulBytes(count, sizeof(OsmParticle), &bytes))
        return;
    const uint8_t* src = guestNonNullSpan(mem, listPtr, bytes);
    if (!src)
        return;
    const uint32_t capped = std::min(count, kMaxParticlesChunk);
    std::vector<OsmParticle> tmp(capped);
    std::memcpy(tmp.data(), src, size_t(capped) * sizeof(OsmParticle));
    h->particles_emit(h->self, ship, tmp.data(), capped);
}

void b_ship_scene_begin(wasmtime_caller_t* env, uint32_t ship)
{
    const OsmHost* h = hostOf(env);
    if (h && h->ship_scene_begin)
        h->ship_scene_begin(h->self, ship);
}

void b_ship_scene_lines(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, float widthPx, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    points &= ~1u;
    if (!h || !h->ship_scene_lines || points == 0 || !getGuestMem(env, &mem))
        return;
    const bool over = points > limits::kPoints;
    if (over)
        points = limits::kPoints & ~1u;
    std::vector<float> xyz;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz))
        return;
    if (over)
        logOverOnce(env, kOverScenePoints, kOverKindShipScene, "osm_ship_scene_lines", "a scene has more than 20,000 points");
    h->ship_scene_lines(h->self, xyz.data(), points, widthPx, rgba);
}

void b_ship_scene_points(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, float sizePx, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->ship_scene_points || points == 0 || !getGuestMem(env, &mem))
        return;
    const bool over = points > limits::kPoints;
    if (over)
        points = limits::kPoints;
    std::vector<float> xyz;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz))
        return;
    if (over)
        logOverOnce(env, kOverScenePoints, kOverKindShipScene, "osm_ship_scene_points", "a scene has more than 20,000 points");
    h->ship_scene_points(h->self, xyz.data(), points, sizePx, rgba);
}

void b_ship_scene_mesh(wasmtime_caller_t* env, uint32_t xyzPtr, uint32_t points, uint32_t triPtr, uint32_t indices, uint32_t rgba)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    indices -= indices % 3u;
    if (!h || !h->ship_scene_mesh || points == 0 || indices == 0 || !getGuestMem(env, &mem))
        return;
    if (points > limits::kPoints) {
        logOverOnce(env, kOverScenePoints, kOverKindShipScene, "osm_ship_scene_mesh", "a scene has more than 20,000 points");
        return;
    }
    if (indices > limits::kIndices) {
        logOverOnce(env, kOverSceneIndices, kOverKindShipScene, "osm_ship_scene_mesh", "a scene has more than 40,000 triangles");
        return;
    }
    std::vector<float> xyz;
    std::vector<uint32_t> tri;
    if (!readFloats(mem, xyzPtr, points * 3u, &xyz) || !readU32s(mem, triPtr, indices, &tri))
        return;
    h->ship_scene_mesh(h->self, xyz.data(), points, tri.data(), indices, rgba);
}

void b_ship_scene_text(wasmtime_caller_t* env, float x, float y, float z, float sizeFt, uint32_t align, uint32_t rgba, uint32_t textPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray text;
    if (!h || !h->ship_scene_text || !getGuestMem(env, &mem) || !readGuestCString(mem, textPtr, limits::kTextBytes, &text))
        return;
    h->ship_scene_text(h->self, x, y, z, sizeFt, align, rgba, text.constData());
}

void b_ship_scene_end(wasmtime_caller_t* env)
{
    const OsmHost* h = hostOf(env);
    if (h && h->ship_scene_end)
        h->ship_scene_end(h->self);
}

void b_light_set(wasmtime_caller_t* env, uint32_t ship, uint32_t slot, uint32_t lightPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    OsmLight light = {};
    if (!h || !h->light_set || !getGuestMem(env, &mem) || !readStruct(mem, lightPtr, &light))
        return;
    h->light_set(h->self, ship, slot, &light);
}

void b_light_clear(wasmtime_caller_t* env, uint32_t ship, uint32_t slot)
{
    const OsmHost* h = hostOf(env);
    if (h && h->light_clear)
        h->light_clear(h->self, ship, slot);
}

void b_room_light_scale(wasmtime_caller_t* env, uint32_t ship, uint32_t roomNamePtr, float r, float g, float b)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray roomName;
    const char* roomCStr = nullptr;
    if (!h || !h->room_light_scale || !getGuestMem(env, &mem) || !readOptionalGuestIdentifier(mem, roomNamePtr, 128, &roomName, &roomCStr))
        return;
    h->room_light_scale(h->self, ship, roomCStr, r, g, b);
}

uint32_t b_parts_tagged(wasmtime_caller_t* env, uint32_t ship, uint32_t prefixPtr, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray prefix;
    const char* prefixCStr = nullptr;
    if (!h || !h->parts_tagged || !getGuestMem(env, &mem) || !readOptionalGuestIdentifier(mem, prefixPtr, 128, &prefix, &prefixCStr))
        return 0;
    uint32_t written = 0;
    const uint32_t count = callStructBatch<OsmTaggedPart>(
        env, outPtr, stride, most,
        [&](OsmTaggedPart* out, uint32_t st, uint32_t m) {
            return h->parts_tagged(h->self, ship, prefixCStr, out, st, m);
        },
        1u, &written);
    sanitizeTaggedPartGroups(env, outPtr, stride, written);
    return count;
}

void b_part_hide(wasmtime_caller_t* env, uint32_t ship, uint32_t partId, uint32_t hidden)
{
    const OsmHost* h = hostOf(env);
    if (h && h->part_hide)
        h->part_hide(h->self, ship, static_cast<uint16_t>(partId & 0xffffu), hidden);
}

uint32_t b_part_mesh_of(wasmtime_caller_t* env, uint32_t ship, uint32_t partId)
{
    const OsmHost* h = hostOf(env);
    return (h && h->part_mesh_of) ? h->part_mesh_of(h->self, ship, static_cast<uint16_t>(partId & 0xffffu)) : 0;
}

uint32_t b_mesh_create(wasmtime_caller_t* env, uint32_t descPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->mesh_create || !getGuestMem(env, &mem))
        return 0;
    const uint8_t* raw = guestNonNullSpan(mem, descPtr, kWasmMeshDescBytes);
    if (!raw)
        return 0;

    // 48-byte wasm32 OsmMeshDesc layout -> 80-byte x86_64 OsmMeshDesc.
    const uint32_t posPtr = readGuestU32(raw, 0);
    const uint32_t normPtr = readGuestU32(raw, 4);
    const uint32_t uvPtr = readGuestU32(raw, 8);
    const uint32_t vertexCount = readGuestU32(raw, 12);
    const uint32_t idxPtr = readGuestU32(raw, 16);
    const uint32_t indexCount = readGuestU32(raw, 20);
    const uint32_t texPtr = readGuestU32(raw, 24);
    const uint32_t texW = readGuestU32(raw, 28);
    const uint32_t texH = readGuestU32(raw, 32);
    const float emissive = readGuestF32(raw, 36);
    const uint32_t doubleSided = readGuestU32(raw, 40);
    const uint32_t packIdPtr = readGuestU32(raw, 44);

    if (vertexCount == 0 || indexCount < 3 || (indexCount % 3u) != 0)
        return 0;
    const uint32_t triCount = indexCount / 3u;
    if (triCount == 0 || triCount > kMaxMeshTrianglesPerPack)
        return 0;

    // Enforce combined 32 MiB pack budget BEFORE allocating host vectors (blocks aliased-pointer heap amplification).
    uint64_t posFloats = 0, uvFloats = 0, posBytes = 0, normBytes = 0, uvBytes = 0, idxBytes = 0;
    uint64_t texPixels = 0, texBytes = 0, totalBytes = 0;
    if (!mulBytes(vertexCount, 3, &posFloats) || posFloats > std::numeric_limits<uint32_t>::max())
        return 0;
    if (!mulBytes(vertexCount, 2, &uvFloats) || uvFloats > std::numeric_limits<uint32_t>::max())
        return 0;
    if (!mulBytes(posFloats, sizeof(float), &posBytes) ||
        !mulBytes(indexCount, sizeof(uint32_t), &idxBytes))
        return 0;
    if (normPtr != 0)
        normBytes = posBytes;
    if (uvPtr != 0 && !mulBytes(uvFloats, sizeof(float), &uvBytes))
        return 0;

    const uint8_t* texSrc = nullptr;
    uint32_t outTexW = 0;
    uint32_t outTexH = 0;
    if (texPtr != 0 && texW > 0 && texH > 0) {
        if (!mulBytes(texW, texH, &texPixels) || !mulBytes(texPixels, 4, &texBytes) || texBytes > kMaxMeshPackBytes)
            return 0;
        outTexW = texW;
        outTexH = texH;
    }

    if (!addBytes(posBytes, normBytes, &totalBytes) ||
        !addBytes(totalBytes, uvBytes, &totalBytes) ||
        !addBytes(totalBytes, idxBytes, &totalBytes) ||
        !addBytes(totalBytes, texBytes, &totalBytes) ||
        totalBytes > kMaxMeshPackBytes)
        return 0;

    if (texBytes > 0) {
        texSrc = guestNonNullSpan(mem, texPtr, texBytes);
        if (!texSrc)
            return 0;
    }

    QByteArray packId;
    const char* packCStr = nullptr;
    if (!readOptionalGuestIdentifier(mem, packIdPtr, 64, &packId, &packCStr))
        return 0;

    // Validate all nested guest spans before allocating host copies.
    if (!guestNonNullSpan(mem, posPtr, posBytes) || !guestNonNullSpan(mem, idxPtr, idxBytes))
        return 0;
    if (normPtr != 0 && !guestNonNullSpan(mem, normPtr, normBytes))
        return 0;
    if (uvPtr != 0 && !guestNonNullSpan(mem, uvPtr, uvBytes))
        return 0;

    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint32_t> indices;
    if (!readFloats(mem, posPtr, uint32_t(posFloats), &positions))
        return 0;
    if (!readU32s(mem, idxPtr, indexCount, &indices))
        return 0;
    if (normPtr != 0 && !readFloats(mem, normPtr, uint32_t(posFloats), &normals))
        return 0;
    if (uvPtr != 0 && !readFloats(mem, uvPtr, uint32_t(uvFloats), &uvs))
        return 0;

    OsmMeshDesc desc = {};
    desc.positions = positions.data();
    desc.normals = normals.empty() ? nullptr : normals.data();
    desc.uvs = uvs.empty() ? nullptr : uvs.data();
    desc.vertex_count = vertexCount;
    desc.indices = indices.data();
    desc.index_count = indexCount;
    desc.texture_rgba = texSrc;
    desc.texture_w = outTexW;
    desc.texture_h = outTexH;
    desc.emissive = emissive;
    desc.double_sided = doubleSided;
    desc.pack_id = packCStr;
    return h->mesh_create(h->self, &desc);
}

void b_mesh_free(wasmtime_caller_t* env, uint32_t mesh)
{
    const OsmHost* h = hostOf(env);
    if (h && h->mesh_free)
        h->mesh_free(h->self, mesh);
}

void b_draw_mesh(wasmtime_caller_t* env, uint32_t ship, uint32_t mesh, uint32_t mat4Ptr, uint32_t tintRgba, float emissive)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->draw_mesh || !getGuestMem(env, &mem))
        return;
    const uint8_t* p = guestNonNullSpan(mem, mat4Ptr, 16u * sizeof(float));
    if (!p)
        return;
    float mat4[16];
    std::memcpy(mat4, p, sizeof(mat4));
    h->draw_mesh(h->self, ship, mesh, mat4, tintRgba, emissive);
}

uint32_t b_pack_list(wasmtime_caller_t* env, uint32_t packTypePtr, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray packType;
    const char* typeCStr = nullptr;
    if (!h || !h->pack_list || !getGuestMem(env, &mem) || !readOptionalGuestIdentifier(mem, packTypePtr, 32, &packType, &typeCStr))
        return 0;
    return callStringBatch(env, outPtr, stride, most, 1u, [&](char* out, uint32_t st, uint32_t m) {
        return h->pack_list(h->self, typeCStr, out, st, m);
    });
}

uint32_t b_pack_file(wasmtime_caller_t* env, uint32_t packIdPtr, uint32_t filePtr, uint32_t outPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray packId, file;
    const char* packCStr = nullptr;
    if (!h || !h->pack_file || !getGuestMem(env, &mem))
        return 0;
    if (!readOptionalGuestIdentifier(mem, packIdPtr, 64, &packId, &packCStr) || !readGuestIdentifier(mem, filePtr, 256, &file))
        return 0;
    if (outPtr == 0 || most == 0)
        return h->pack_file(h->self, packCStr, file.constData(), nullptr, 0);
    uint8_t* dst = guestNonNullSpan(mem, outPtr, most);
    if (!dst)
        return 0;
    return h->pack_file(h->self, packCStr, file.constData(), dst, most);
}

uint32_t b_image_decode(wasmtime_caller_t* env, uint32_t dataPtr, uint32_t len, uint32_t outWPtr, uint32_t outHPtr, uint32_t outRgbaPtr, uint32_t maxBytes)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->image_decode || !getGuestMem(env, &mem))
        return 0;
    uint8_t* wDst = outWPtr ? guestNonNullSpan(mem, outWPtr, 4) : nullptr;
    uint8_t* hDst = outHPtr ? guestNonNullSpan(mem, outHPtr, 4) : nullptr;
    const uint32_t zero = 0;
    if (wDst)
        std::memcpy(wDst, &zero, 4);
    if (hDst)
        std::memcpy(hDst, &zero, 4);
    if (len == 0 || !wDst || !hDst)
        return 0;
    const uint8_t* src = guestNonNullSpan(mem, dataPtr, len);
    if (!src)
        return 0;
    uint8_t* rgbaDst = nullptr;
    if (outRgbaPtr != 0) {
        if (maxBytes == 0)
            return 0;
        rgbaDst = guestNonNullSpan(mem, outRgbaPtr, maxBytes);
        if (!rgbaDst)
            return 0;
    }
    uint32_t w = 0, hPx = 0;
    const uint32_t ok = h->image_decode(h->self, src, len, &w, &hPx, rgbaDst, rgbaDst ? maxBytes : 0);
    std::memcpy(wDst, &w, 4);
    std::memcpy(hDst, &hPx, 4);
    return ok;
}

// ================================================================ API 1.2 (18)

uint32_t b_rooms(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->rooms)
        return 0;
    return callStructBatch<OsmRoom>(env, outPtr, stride, most, [&](OsmRoom* out, uint32_t st, uint32_t m) {
        return h->rooms(h->self, ship, out, st, m);
    });
}

uint32_t b_repair_needs(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->repair_needs)
        return 0;
    return callStructBatch<OsmNeed>(env, outPtr, stride, most, [&](OsmNeed* out, uint32_t st, uint32_t m) {
        return h->repair_needs(h->self, ship, out, st, m);
    });
}

uint32_t b_shots(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->shots)
        return 0;
    return callStructBatch<OsmShot>(env, outPtr, stride, most, [&](OsmShot* out, uint32_t st, uint32_t m) {
        return h->shots(h->self, ship, out, st, m);
    });
}

uint32_t b_weapons(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->weapons)
        return 0;
    return callStructBatch<OsmWeapon>(env, outPtr, stride, most, [&](OsmWeapon* out, uint32_t st, uint32_t m) {
        return h->weapons(h->self, ship, out, st, m);
    });
}

int32_t b_where(wasmtime_caller_t* env, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->where)
        return 0;
    return callSizedOut<OsmWhere, int32_t>(env, outPtr, [&](OsmWhere* out) {
        return h->where(h->self, out);
    });
}

uint32_t b_map_version(wasmtime_caller_t* env)
{
    const OsmHost* h = hostOf(env);
    return (h && h->map_version) ? h->map_version(h->self) : 0;
}

uint32_t b_map_stars(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->map_stars)
        return 0;
    return callStructBatch<OsmMapStar>(env, outPtr, stride, most, [&](OsmMapStar* out, uint32_t st, uint32_t m) {
        return h->map_stars(h->self, out, st, m);
    });
}

uint32_t b_map_lanes(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->map_lanes)
        return 0;
    return callStructBatch<OsmMapLane>(env, outPtr, stride, most, [&](OsmMapLane* out, uint32_t st, uint32_t m) {
        return h->map_lanes(h->self, out, st, m);
    });
}

uint32_t b_map_route(wasmtime_caller_t* env, uint32_t ship, uint32_t starIdsPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->map_route)
        return 0;
    if (starIdsPtr == 0 || most == 0)
        return h->map_route(h->self, ship, nullptr, 0);
    GuestMem mem;
    if (!getGuestMem(env, &mem))
        return 0;
    uint64_t bytes = 0;
    if (!mulBytes(most, sizeof(uint32_t), &bytes))
        return 0;
    uint8_t* dst = guestNonNullSpan(mem, starIdsPtr, bytes);
    if (!dst)
        return 0;
    const uint32_t total = h->map_route(h->self, ship, nullptr, 0);
    const uint32_t copyN = std::min(total, most);
    if (copyN == 0)
        return total;
    const uint32_t allocN = std::min(copyN, kMaxRouteChunk);
    std::vector<uint32_t> tmp(allocN);
    const uint32_t actual = h->map_route(h->self, ship, tmp.data(), allocN);
    const uint32_t written = std::min(actual, allocN);
    std::memcpy(dst, tmp.data(), size_t(written) * sizeof(uint32_t));
    // Never report more entries than were actually copied when allocN truncated the caller's span
    // (either at kMaxRouteChunk or due to route growth between query and copy).
    return (actual > allocN && most > allocN) ? written : actual;
}

int32_t b_map_here(wasmtime_caller_t* env, uint32_t ship, uint32_t atPtr, uint32_t selectedStarPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->map_here || !getGuestMem(env, &mem))
        return 0;
    uint8_t* atDst = nullptr;
    uint8_t* starDst = nullptr;
    if (atPtr != 0) {
        atDst = guestNonNullSpan(mem, atPtr, 12);
        if (!atDst)
            return 0;
    }
    if (selectedStarPtr != 0) {
        starDst = guestNonNullSpan(mem, selectedStarPtr, 4);
        if (!starDst)
            return 0;
    }
    float at[3] = {};
    uint32_t selected = 0;
    const int32_t ok = h->map_here(h->self, ship, atDst ? at : nullptr, starDst ? &selected : nullptr);
    if (!ok) {
        std::memset(at, 0, sizeof(at));
        selected = 0;
    }
    if (atDst)
        std::memcpy(atDst, at, 12);
    if (starDst)
        std::memcpy(starDst, &selected, 4);
    return ok;
}

int32_t b_map_galaxy(wasmtime_caller_t* env, uint32_t wPtr, uint32_t hPtr, uint32_t radiusPtr, uint32_t corePtr, uint32_t rgbaPtr, uint32_t maxBytes)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->map_galaxy || !getGuestMem(env, &mem))
        return 0;
    uint8_t* wDst = wPtr ? guestNonNullSpan(mem, wPtr, 4) : nullptr;
    uint8_t* hDst = hPtr ? guestNonNullSpan(mem, hPtr, 4) : nullptr;
    uint8_t* rDst = radiusPtr ? guestNonNullSpan(mem, radiusPtr, 4) : nullptr;
    uint8_t* cDst = corePtr ? guestNonNullSpan(mem, corePtr, 4) : nullptr;
    if ((wPtr && !wDst) || (hPtr && !hDst) || (radiusPtr && !rDst) || (corePtr && !cDst))
        return 0;
    uint8_t* rgbaDst = nullptr;
    if (rgbaPtr != 0) {
        if (maxBytes == 0)
            return 0;
        rgbaDst = guestNonNullSpan(mem, rgbaPtr, maxBytes);
        if (!rgbaDst)
            return 0;
    }
    uint32_t w = 0, hPx = 0;
    float radius = 0.f, core = 0.f;
    const int32_t ok = h->map_galaxy(h->self, wDst ? &w : nullptr, hDst ? &hPx : nullptr,
                                     rDst ? &radius : nullptr, cDst ? &core : nullptr,
                                     rgbaDst, rgbaDst ? maxBytes : 0);
    if (ok) {
        if (wDst) std::memcpy(wDst, &w, 4);
        if (hDst) std::memcpy(hDst, &hPx, 4);
        if (rDst) std::memcpy(rDst, &radius, 4);
        if (cDst) std::memcpy(cDst, &core, 4);
    }
    return ok;
}

uint32_t b_files(wasmtime_caller_t* env, uint32_t optionPtr, uint32_t namesPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray option;
    if (!h || !h->files || !getGuestMem(env, &mem) || !readGuestIdentifier(mem, optionPtr, 128, &option))
        return 0;
    return callStringBatch(env, namesPtr, stride, most, 1u, [&](char* out, uint32_t st, uint32_t m) {
        return h->files(h->self, option.constData(), out, st, m);
    });
}

uint32_t b_file_read(wasmtime_caller_t* env, uint32_t optionPtr, uint32_t namePtr, uint32_t offset, uint32_t outPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray option, name;
    if (!h || !h->file_read || most == 0 || !getGuestMem(env, &mem))
        return 0;
    if (!readGuestIdentifier(mem, optionPtr, 128, &option) || !readGuestIdentifier(mem, namePtr, 512, &name))
        return 0;
    uint8_t* dst = guestNonNullSpan(mem, outPtr, most);
    if (!dst)
        return 0;
    return h->file_read(h->self, option.constData(), name.constData(), offset, dst, most);
}

int32_t b_music_play(wasmtime_caller_t* env, uint32_t optionPtr, uint32_t namePtr, float gain, float fadeS, uint32_t loop)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray option, name;
    if (!h || !h->music_play || !getGuestMem(env, &mem))
        return 0;
    if (!readGuestIdentifier(mem, optionPtr, 128, &option) || !readGuestIdentifier(mem, namePtr, 512, &name))
        return 0;
    return h->music_play(h->self, option.constData(), name.constData(), gain, fadeS, loop);
}

void b_music_stop(wasmtime_caller_t* env, float fadeS)
{
    const OsmHost* h = hostOf(env);
    if (h && h->music_stop)
        h->music_stop(h->self, fadeS);
}

int32_t b_panel_view(wasmtime_caller_t* env, uint32_t display, uint32_t px)
{
    const OsmHost* h = hostOf(env);
    return (h && h->panel_view) ? h->panel_view(h->self, display, px) : 0;
}

int32_t b_ship_aboard(wasmtime_caller_t* env, uint32_t ship)
{
    const OsmHost* h = hostOf(env);
    return (h && h->ship_aboard) ? h->ship_aboard(h->self, ship) : 0;
}

int32_t b_sound_playing(wasmtime_caller_t* env, uint32_t voice)
{
    const OsmHost* h = hostOf(env);
    return (h && h->sound_playing) ? h->sound_playing(h->self, voice) : 0;
}

// ================================================================ API 1.3 (34)

uint32_t b_archetype_from_species(wasmtime_caller_t* env, uint32_t descPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    OsmArchetypeDesc desc = {};
    if (!h || !h->archetype_from_species || !getGuestMem(env, &mem) || !readStruct(mem, descPtr, &desc))
        return 0;
    return h->archetype_from_species(h->self, &desc);
}

uint32_t b_archetype_ready(wasmtime_caller_t* env, uint32_t arch)
{
    const OsmHost* h = hostOf(env);
    return (h && h->archetype_ready) ? h->archetype_ready(h->self, arch) : 0;
}

void b_archetype_free(wasmtime_caller_t* env, uint32_t arch)
{
    const OsmHost* h = hostOf(env);
    if (h && h->archetype_free)
        h->archetype_free(h->self, arch);
}

uint32_t b_clip_load(wasmtime_caller_t* env, uint32_t packIdPtr, uint32_t filePtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray packId, file;
    const char* packCStr = nullptr;
    if (!h || !h->clip_load || !getGuestMem(env, &mem))
        return 0;
    if (!readOptionalGuestIdentifier(mem, packIdPtr, 64, &packId, &packCStr) || !readGuestIdentifier(mem, filePtr, 256, &file))
        return 0;
    return h->clip_load(h->self, packCStr, file.constData());
}

uint32_t b_actors_submit(wasmtime_caller_t* env, uint32_t frameKind, uint32_t frameHandle, uint32_t listPtr, uint32_t stride, uint32_t count)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->actors_submit)
        return 0;
    if (listPtr == 0 || count == 0)
        return h->actors_submit(h->self, frameKind, frameHandle, nullptr, 0, 0);
    if (stride < sizeof(uint32_t))
        return 0;
    GuestMem mem;
    if (!getGuestMem(env, &mem))
        return 0;
    uint64_t totalBytes = 0;
    if (!mulBytes(count, stride, &totalBytes))
        return 0;
    const uint8_t* src = guestNonNullSpan(mem, listPtr, totalBytes);
    if (!src)
        return 0;
    const uint32_t n = std::min(count, kMaxActorsCopy);
    std::vector<OsmActorInstance> tmp(n);
    const size_t elemBytes = std::min<size_t>(stride, sizeof(OsmActorInstance));
    for (uint32_t i = 0; i < n; ++i)
        std::memcpy(&tmp[i], src + size_t(i) * size_t(stride), elemBytes);
    return h->actors_submit(h->self, frameKind, frameHandle, tmp.data(), uint32_t(sizeof(OsmActorInstance)), n);
}

uint32_t b_ship_walk_rooms(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_walk_rooms)
        return 0;
    return callStructBatch<OsmWalkRoom>(env, outPtr, stride, most, [&](OsmWalkRoom* out, uint32_t st, uint32_t m) {
        return h->ship_walk_rooms(h->self, ship, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_ship_walk_edges(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_walk_edges)
        return 0;
    return callStructBatch<OsmWalkEdge>(env, outPtr, stride, most, [&](OsmWalkEdge* out, uint32_t st, uint32_t m) {
        return h->ship_walk_edges(h->self, ship, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_ship_walk_spots(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_walk_spots)
        return 0;
    return callStructBatch<OsmWalkSpot>(env, outPtr, stride, most, [&](OsmWalkSpot* out, uint32_t st, uint32_t m) {
        return h->ship_walk_spots(h->self, ship, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_ship_floor_sample(wasmtime_caller_t* env, uint32_t ship, uint32_t atPtr, uint32_t upPtr, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->ship_floor_sample || !getGuestMem(env, &mem))
        return 0;
    const uint8_t* atSrc = guestNonNullSpan(mem, atPtr, 12);
    const uint8_t* upSrc = upPtr ? guestNonNullSpan(mem, upPtr, 12) : nullptr;
    if (!atSrc || (upPtr && !upSrc))
        return 0;
    float at[3] = {}, up[3] = {};
    std::memcpy(at, atSrc, 12);
    if (upSrc)
        std::memcpy(up, upSrc, 12);
    return callSizedOut<OsmFloorSample, uint32_t>(env, outPtr, [&](OsmFloorSample* out) {
        return h->ship_floor_sample(h->self, ship, at, upSrc ? up : nullptr, out);
    });
}

uint32_t b_ship_roster(wasmtime_caller_t* env, uint32_t ship, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->ship_roster)
        return 0;
    return callStructBatch<OsmRosterEntry>(env, outPtr, stride, most, [&](OsmRosterEntry* out, uint32_t st, uint32_t m) {
        return h->ship_roster(h->self, ship, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_empire_person_name(wasmtime_caller_t* env, uint32_t empireId, uint32_t seed, uint32_t sex, uint32_t outPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->empire_person_name || most == 0 || !getGuestMem(env, &mem))
        return 0;
    uint8_t* dst = guestNonNullSpan(mem, outPtr, most);
    if (!dst)
        return 0;
    return h->empire_person_name(h->self, empireId, seed, sex, reinterpret_cast<char*>(dst), most);
}

uint32_t b_city_info(wasmtime_caller_t* env, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->city_info)
        return 0;
    return callSizedOut<OsmCityInfo, uint32_t>(env, outPtr, [&](OsmCityInfo* out) {
        return h->city_info(h->self, out);
    });
}

uint32_t b_city_buildings(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->city_buildings)
        return 0;
    const size_t elemBytes = std::min<size_t>(stride, sizeof(OsmBuildingInfo));
    const size_t entOff = offsetof(OsmBuildingInfo, entrances);
    const uint32_t maxEnt = (elemBytes > entOff) ? uint32_t((elemBytes - entOff) / sizeof(OsmBuildingInfo::entrances[0])) : 0u;
    return callStructBatch<OsmBuildingInfo>(env, outPtr, stride, most, [&](OsmBuildingInfo* out, uint32_t st, uint32_t m) {
        const uint32_t total = h->city_buildings(h->self, out, st, m);
        if (out && stride < sizeof(OsmBuildingInfo)) {
            const uint32_t written = std::min(total, m);
            for (uint32_t i = 0; i < written; ++i) {
                if (out[i].entrance_count > maxEnt)
                    out[i].entrance_count = maxEnt;
            }
        }
        return total;
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_world_roads(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->world_roads)
        return 0;
    return callStructBatch<OsmRoadSegment>(env, outPtr, stride, most, [&](OsmRoadSegment* out, uint32_t st, uint32_t m) {
        return h->world_roads(h->self, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_city_fences(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->city_fences)
        return 0;
    return callStructBatch<OsmFenceSegment>(env, outPtr, stride, most, [&](OsmFenceSegment* out, uint32_t st, uint32_t m) {
        return h->city_fences(h->self, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_building_walk_rooms(wasmtime_caller_t* env, uint32_t building, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->building_walk_rooms)
        return 0;
    return callStructBatch<OsmWalkRoom>(env, outPtr, stride, most, [&](OsmWalkRoom* out, uint32_t st, uint32_t m) {
        return h->building_walk_rooms(h->self, building, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_building_walk_edges(wasmtime_caller_t* env, uint32_t building, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->building_walk_edges)
        return 0;
    return callStructBatch<OsmWalkEdge>(env, outPtr, stride, most, [&](OsmWalkEdge* out, uint32_t st, uint32_t m) {
        return h->building_walk_edges(h->self, building, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_building_walk_spots(wasmtime_caller_t* env, uint32_t building, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->building_walk_spots)
        return 0;
    return callStructBatch<OsmWalkSpot>(env, outPtr, stride, most, [&](OsmWalkSpot* out, uint32_t st, uint32_t m) {
        return h->building_walk_spots(h->self, building, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_building_parts_tagged(wasmtime_caller_t* env, uint32_t building, uint32_t tagPtr, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray tag;
    const char* tagCStr = nullptr;
    if (!h || !h->building_parts_tagged || !getGuestMem(env, &mem) || !readOptionalGuestIdentifier(mem, tagPtr, 128, &tag, &tagCStr))
        return 0;
    uint32_t written = 0;
    const uint32_t count = callStructBatch<OsmTaggedPart>(
        env, outPtr, stride, most,
        [&](OsmTaggedPart* out, uint32_t st, uint32_t m) {
            return h->building_parts_tagged(h->self, building, tagCStr, out, st, m);
        },
        uint32_t(sizeof(uint32_t)), &written);
    sanitizeTaggedPartGroups(env, outPtr, stride, written);
    return count;
}

uint32_t b_world_surface_sample(wasmtime_caller_t* env, uint32_t atPtr, float refAltMsl, uint32_t platformHint, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->world_surface_sample || !getGuestMem(env, &mem))
        return 0;
    const uint8_t* atSrc = guestNonNullSpan(mem, atPtr, 12);
    if (!atSrc)
        return 0;
    float at[3] = {};
    std::memcpy(at, atSrc, 12);
    return callSizedOut<OsmSurfaceSample, uint32_t>(env, outPtr, [&](OsmSurfaceSample* out) {
        return h->world_surface_sample(h->self, at, refAltMsl, platformHint, out);
    });
}

uint32_t b_world_frame(wasmtime_caller_t* env, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->world_frame)
        return 0;
    return callSizedOut<OsmWorldFrame, uint32_t>(env, outPtr, [&](OsmWorldFrame* out) {
        return h->world_frame(h->self, out);
    });
}

uint32_t b_server_actors(wasmtime_caller_t* env, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->server_actors)
        return 0;
    return callStructBatch<OsmServerActor>(env, outPtr, stride, most, [&](OsmServerActor* out, uint32_t st, uint32_t m) {
        return h->server_actors(h->self, out, st, m);
    }, uint32_t(sizeof(uint32_t)));
}

uint32_t b_server_actor_cue(wasmtime_caller_t* env, uint32_t atomId, uint32_t cuePtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    OsmActorCue cue = {};
    if (!h || !h->server_actor_cue || !getGuestMem(env, &mem) || !readStruct(mem, cuePtr, &cue))
        return 0;
    return h->server_actor_cue(h->self, atomId, &cue);
}

uint32_t b_server_walker_mode(wasmtime_caller_t* env, uint32_t mode)
{
    const OsmHost* h = hostOf(env);
    return (h && h->server_walker_mode) ? h->server_walker_mode(h->self, mode) : 0;
}

uint32_t b_player_view(wasmtime_caller_t* env, uint32_t outPtr)
{
    const OsmHost* h = hostOf(env);
    if (!h || !h->player_view)
        return 0;
    return callSizedOut<OsmPlayerView, uint32_t>(env, outPtr, [&](OsmPlayerView* out) {
        return h->player_view(h->self, out);
    });
}

uint32_t b_speech_bubble(wasmtime_caller_t* env, uint32_t actorId, uint32_t textPtr, float durationS, uint32_t style)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray text;
    if (!h || !h->speech_bubble || !getGuestMem(env, &mem) || !readGuestCString(mem, textPtr, 128, &text))
        return 0;
    return h->speech_bubble(h->self, actorId, text.constData(), durationS, style);
}

void b_ui_prompt(wasmtime_caller_t* env, uint32_t actorId, uint32_t keyLabelPtr, uint32_t textPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray keyLabel, text;
    const char* keyCStr = nullptr;
    const char* textCStr = nullptr;
    if (!h || !h->ui_prompt || !getGuestMem(env, &mem))
        return;
    if (!readOptionalGuestCString(mem, keyLabelPtr, 16, &keyLabel, &keyCStr) ||
        !readOptionalGuestCString(mem, textPtr, 96, &text, &textCStr))
        return;
    h->ui_prompt(h->self, actorId, keyCStr, textCStr);
}

uint32_t b_ui_card_open(wasmtime_caller_t* env, uint32_t cardPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    OsmDialogueCard card = {};
    if (!h || !h->ui_card_open || !getGuestMem(env, &mem) || !readSizedInputStruct(mem, cardPtr, &card))
        return 0;
    return h->ui_card_open(h->self, &card);
}

void b_ui_card_close(wasmtime_caller_t* env)
{
    const OsmHost* h = hostOf(env);
    if (h && h->ui_card_close)
        h->ui_card_close(h->self);
}

uint32_t b_store_get(wasmtime_caller_t* env, uint32_t keyPtr, uint32_t outPtr, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray key;
    if (!h || !h->store_get || !getGuestMem(env, &mem) || !readGuestIdentifier(mem, keyPtr, 128, &key))
        return 0;
    if (outPtr == 0 || most == 0)
        return h->store_get(h->self, key.constData(), nullptr, 0);
    uint8_t* dst = guestNonNullSpan(mem, outPtr, most);
    if (!dst)
        return 0;
    return h->store_get(h->self, key.constData(), dst, most);
}

uint32_t b_store_set(wasmtime_caller_t* env, uint32_t keyPtr, uint32_t dataPtr, uint32_t len)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray key;
    if (!h || !h->store_set || !getGuestMem(env, &mem) || !readGuestIdentifier(mem, keyPtr, 128, &key))
        return 0;
    if (len == 0)
        return h->store_set(h->self, key.constData(), nullptr, 0);
    const uint8_t* src = guestNonNullSpan(mem, dataPtr, len);
    if (!src)
        return 0;
    return h->store_set(h->self, key.constData(), src, len);
}

uint32_t b_store_del(wasmtime_caller_t* env, uint32_t keyPtr)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray key;
    if (!h || !h->store_del || !getGuestMem(env, &mem) || !readGuestIdentifier(mem, keyPtr, 128, &key))
        return 0;
    return h->store_del(h->self, key.constData());
}

uint32_t b_store_list(wasmtime_caller_t* env, uint32_t prefixPtr, uint32_t outPtr, uint32_t stride, uint32_t most)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    QByteArray prefix;
    const char* prefixCStr = nullptr;
    if (!h || !h->store_list || !getGuestMem(env, &mem) || !readOptionalGuestIdentifier(mem, prefixPtr, 128, &prefix, &prefixCStr))
        return 0;
    return callStringBatch(env, outPtr, stride, most, 2u, [&](char* out, uint32_t st, uint32_t m) {
        return h->store_list(h->self, prefixCStr, out, st, m);
    });
}

uint32_t b_sound_play_in(wasmtime_caller_t* env, uint32_t sound, uint32_t frameKind, uint32_t frameHandle, uint32_t atPtr, float gain, float pitch, uint32_t flags)
{
    const OsmHost* h = hostOf(env);
    GuestMem mem;
    if (!h || !h->sound_play_in || !getGuestMem(env, &mem))
        return 0;
    float atLocal[3] = {};
    const float* at = nullptr;
    if (atPtr != 0) {
        const uint8_t* p = guestNonNullSpan(mem, atPtr, 12);
        if (!p)
            return 0;
        std::memcpy(atLocal, p, 12);
        at = atLocal;
    }
    return h->sound_play_in(h->self, sound, frameKind, frameHandle, at, gain, pitch, flags);
}

template <class T> struct ValIO;
template <> struct ValIO<uint32_t>
{
    static constexpr wasm_valkind_t kKind = WASM_I32;
    static uint32_t get(const wasmtime_val_raw_t& r) { return static_cast<uint32_t>(r.i32); }
    static void set(wasmtime_val_raw_t& r, uint32_t v) { r.i32 = static_cast<int32_t>(v); }
};
template <> struct ValIO<int32_t>
{
    static constexpr wasm_valkind_t kKind = WASM_I32;
    static int32_t get(const wasmtime_val_raw_t& r) { return r.i32; }
    static void set(wasmtime_val_raw_t& r, int32_t v) { r.i32 = v; }
};
template <> struct ValIO<float>
{
    static constexpr wasm_valkind_t kKind = WASM_F32;
    static float get(const wasmtime_val_raw_t& r) { return r.f32; }
    static void set(wasmtime_val_raw_t& r, float v) { r.f32 = v; }
};

// Excludes host-side C++ call time (up to WasmMod::kMaxHostWaitTicks per callback)
// from the guest Wasm CPU watchdog so slow game/terrain/floor host calls never false-kill a mod.
struct HostCallBudgetGuard
{
    wasmtime_context_t* ctx = nullptr;
    WasmBridgeCtx* bctx = nullptr;
    uint64_t enterEpoch = 0;

    explicit HostCallBudgetGuard(wasmtime_caller_t* caller)
    {
        ctx = caller ? wasmtime_caller_context(caller) : nullptr;
        bctx = ctx ? static_cast<WasmBridgeCtx*>(wasmtime_context_get_data(ctx)) : nullptr;
        if (!bctx || !bctx->inCall) {
            bctx = nullptr;
            return;
        }
        enterEpoch = currentWasmEpoch();
        const uint64_t spent = (enterEpoch >= bctx->lastResumeEpoch) ? (enterEpoch - bctx->lastResumeEpoch) : 0u;
        bctx->guestTicksLeft = (spent >= bctx->guestTicksLeft) ? 0u : (bctx->guestTicksLeft - spent);
        bctx->lastResumeEpoch = enterEpoch;
    }

    ~HostCallBudgetGuard()
    {
        if (!bctx || !ctx)
            return;
        const uint64_t exitEpoch = currentWasmEpoch();
        const uint64_t hostTicks = (exitEpoch >= enterEpoch) ? (exitEpoch - enterEpoch) : 0u;
        if (hostTicks == 0u)
            return;
        const uint64_t cap = WasmMod::kMaxHostWaitTicks;
        const uint64_t room = (bctx->hostTicksCredited < cap) ? (cap - bctx->hostTicksCredited) : 0u;
        const uint64_t credit = std::min(hostTicks, room);
        bctx->hostTicksCredited += credit;
        const uint64_t excess = hostTicks - credit;
        bctx->guestTicksLeft = (excess >= bctx->guestTicksLeft) ? 0u : (bctx->guestTicksLeft - excess);
        bctx->lastResumeEpoch = exitEpoch;
        wasmtime_context_set_epoch_deadline(ctx, bctx->guestTicksLeft);
    }
};

template <class FnPtr> struct OsmFuncTraits;
template <class Ret, class... Args>
struct OsmFuncTraits<Ret (*)(wasmtime_caller_t*, Args...)>
{
    static wasm_functype_t* makeType()
    {
        wasm_valtype_vec_t params = WASM_EMPTY_VEC;
        wasm_valtype_vec_t results = WASM_EMPTY_VEC;
        if constexpr (sizeof...(Args) > 0) {
            wasm_valtype_t* ps[] = {wasm_valtype_new(ValIO<Args>::kKind)...};
            wasm_valtype_vec_new(&params, sizeof...(Args), ps);
        } else {
            wasm_valtype_vec_new_empty(&params);
        }
        if constexpr (!std::is_void_v<Ret>) {
            wasm_valtype_t* rs[] = {wasm_valtype_new(ValIO<Ret>::kKind)};
            wasm_valtype_vec_new(&results, 1, rs);
        } else {
            wasm_valtype_vec_new_empty(&results);
        }
        return wasm_functype_new(&params, &results);
    }

    template <Ret (*Fn)(wasmtime_caller_t*, Args...), size_t... I>
    static wasm_trap_t* invoke(wasmtime_caller_t* caller, wasmtime_val_raw_t* args, size_t n, std::index_sequence<I...>)
    {
        constexpr size_t kRes = std::is_void_v<Ret> ? 0u : 1u;
        constexpr size_t kNeed = sizeof...(Args) > kRes ? sizeof...(Args) : kRes;
        if (n < kNeed)
            return wasmtime_trap_new("osm host call arity mismatch", 28);
        // Copy all arguments before overwriting args[0] with the return value.
        const std::tuple<Args...> vals{ValIO<Args>::get(args[I])...};
        HostCallBudgetGuard budgetGuard(caller);
        if constexpr (std::is_void_v<Ret>) {
            Fn(caller, std::get<I>(vals)...);
        } else {
            const Ret res = Fn(caller, std::get<I>(vals)...);
            ValIO<Ret>::set(args[0], res);
        }
        return nullptr;
    }

    template <Ret (*Fn)(wasmtime_caller_t*, Args...)>
    static wasm_trap_t* thunk(void*, wasmtime_caller_t* caller, wasmtime_val_raw_t* args, size_t n)
    {
        return invoke<Fn>(caller, args, n, std::index_sequence_for<Args...>{});
    }
};

struct OsmImportDef
{
    const char* symbol;
    wasm_functype_t* (*makeType)();
    wasmtime_func_unchecked_callback_t cb;
};

template <auto Fn>
constexpr OsmImportDef osmDef(const char* name)
{
    return {name, &OsmFuncTraits<decltype(Fn)>::makeType, &OsmFuncTraits<decltype(Fn)>::template thunk<Fn>};
}

constexpr OsmImportDef kOsmImports[] = {
    // API 1.0 (25)
    osmDef<b_log>("osm_log"),
    osmDef<b_aboard>("osm_aboard"),
    osmDef<b_viewer>("osm_viewer"),
    osmDef<b_ship_state>("osm_ship_state"),
    osmDef<b_systems>("osm_systems"),
    osmDef<b_stations>("osm_stations"),
    osmDef<b_contacts>("osm_contacts"),
    osmDef<b_contacts_source>("osm_contacts_source"),
    osmDef<b_ship_triangles>("osm_ship_triangles"),
    osmDef<b_option>("osm_option"),
    osmDef<b_pace>("osm_pace"),
    osmDef<b_panel_begin>("osm_panel_begin"),
    osmDef<b_panel_rect>("osm_panel_rect"),
    osmDef<b_panel_line>("osm_panel_line"),
    osmDef<b_panel_shape>("osm_panel_shape"),
    osmDef<b_panel_text>("osm_panel_text"),
    osmDef<b_panel_pixels>("osm_panel_pixels"),
    osmDef<b_panel_end>("osm_panel_end"),
    osmDef<b_scene_begin>("osm_scene_begin"),
    osmDef<b_scene_lines>("osm_scene_lines"),
    osmDef<b_scene_points>("osm_scene_points"),
    osmDef<b_scene_mesh>("osm_scene_mesh"),
    osmDef<b_scene_text>("osm_scene_text"),
    osmDef<b_scene_panel>("osm_scene_panel"),
    osmDef<b_scene_end>("osm_scene_end"),

    // API 1.1 (26)
    osmDef<b_ship_pace>("osm_ship_pace"),
    osmDef<b_sound_load>("osm_sound_load"),
    osmDef<b_sound_play>("osm_sound_play"),
    osmDef<b_sound_stop>("osm_sound_stop"),
    osmDef<b_sound_set>("osm_sound_set"),
    osmDef<b_sound_free>("osm_sound_free"),
    osmDef<b_audio_mute_stock_alert>("osm_audio_mute_stock_alert"),
    osmDef<b_particles_emit>("osm_particles_emit"),
    osmDef<b_ship_scene_begin>("osm_ship_scene_begin"),
    osmDef<b_ship_scene_lines>("osm_ship_scene_lines"),
    osmDef<b_ship_scene_points>("osm_ship_scene_points"),
    osmDef<b_ship_scene_mesh>("osm_ship_scene_mesh"),
    osmDef<b_ship_scene_text>("osm_ship_scene_text"),
    osmDef<b_ship_scene_end>("osm_ship_scene_end"),
    osmDef<b_light_set>("osm_light_set"),
    osmDef<b_light_clear>("osm_light_clear"),
    osmDef<b_room_light_scale>("osm_room_light_scale"),
    osmDef<b_parts_tagged>("osm_parts_tagged"),
    osmDef<b_part_hide>("osm_part_hide"),
    osmDef<b_part_mesh_of>("osm_part_mesh_of"),
    osmDef<b_mesh_create>("osm_mesh_create"),
    osmDef<b_mesh_free>("osm_mesh_free"),
    osmDef<b_draw_mesh>("osm_draw_mesh"),
    osmDef<b_pack_list>("osm_pack_list"),
    osmDef<b_pack_file>("osm_pack_file"),
    osmDef<b_image_decode>("osm_image_decode"),

    // API 1.2 (18)
    osmDef<b_rooms>("osm_rooms"),
    osmDef<b_repair_needs>("osm_repair_needs"),
    osmDef<b_shots>("osm_shots"),
    osmDef<b_weapons>("osm_weapons"),
    osmDef<b_where>("osm_where"),
    osmDef<b_map_version>("osm_map_version"),
    osmDef<b_map_stars>("osm_map_stars"),
    osmDef<b_map_lanes>("osm_map_lanes"),
    osmDef<b_map_route>("osm_map_route"),
    osmDef<b_map_here>("osm_map_here"),
    osmDef<b_map_galaxy>("osm_map_galaxy"),
    osmDef<b_files>("osm_files"),
    osmDef<b_file_read>("osm_file_read"),
    osmDef<b_music_play>("osm_music_play"),
    osmDef<b_music_stop>("osm_music_stop"),
    osmDef<b_panel_view>("osm_panel_view"),
    osmDef<b_ship_aboard>("osm_ship_aboard"),
    osmDef<b_sound_playing>("osm_sound_playing"),

    // API 1.3 (34)
    osmDef<b_archetype_from_species>("osm_archetype_from_species"),
    osmDef<b_archetype_ready>("osm_archetype_ready"),
    osmDef<b_archetype_free>("osm_archetype_free"),
    osmDef<b_clip_load>("osm_clip_load"),
    osmDef<b_actors_submit>("osm_actors_submit"),
    osmDef<b_ship_walk_rooms>("osm_ship_walk_rooms"),
    osmDef<b_ship_walk_edges>("osm_ship_walk_edges"),
    osmDef<b_ship_walk_spots>("osm_ship_walk_spots"),
    osmDef<b_ship_floor_sample>("osm_ship_floor_sample"),
    osmDef<b_ship_roster>("osm_ship_roster"),
    osmDef<b_empire_person_name>("osm_empire_person_name"),
    osmDef<b_city_info>("osm_city_info"),
    osmDef<b_city_buildings>("osm_city_buildings"),
    osmDef<b_world_roads>("osm_world_roads"),
    osmDef<b_city_fences>("osm_city_fences"),
    osmDef<b_building_walk_rooms>("osm_building_walk_rooms"),
    osmDef<b_building_walk_edges>("osm_building_walk_edges"),
    osmDef<b_building_walk_spots>("osm_building_walk_spots"),
    osmDef<b_building_parts_tagged>("osm_building_parts_tagged"),
    osmDef<b_world_surface_sample>("osm_world_surface_sample"),
    osmDef<b_world_frame>("osm_world_frame"),
    osmDef<b_server_actors>("osm_server_actors"),
    osmDef<b_server_actor_cue>("osm_server_actor_cue"),
    osmDef<b_server_walker_mode>("osm_server_walker_mode"),
    osmDef<b_player_view>("osm_player_view"),
    osmDef<b_speech_bubble>("osm_speech_bubble"),
    osmDef<b_ui_prompt>("osm_ui_prompt"),
    osmDef<b_ui_card_open>("osm_ui_card_open"),
    osmDef<b_ui_card_close>("osm_ui_card_close"),
    osmDef<b_store_get>("osm_store_get"),
    osmDef<b_store_set>("osm_store_set"),
    osmDef<b_store_del>("osm_store_del"),
    osmDef<b_store_list>("osm_store_list"),
    osmDef<b_sound_play_in>("osm_sound_play_in"),
};

constexpr uint32_t kOsmImportCount = uint32_t(sizeof(kOsmImports) / sizeof(kOsmImports[0]));
static_assert(kOsmImportCount == 103u, "API 1.3 defines exactly 103 OsmHost imports");
static_assert(sizeof(OsmHost) == 8 + (1 + kOsmImportCount) * sizeof(void*), "OsmHost slot count mismatch");

} // namespace

bool defineOsmImports(wasmtime_linker* linker, QString* errOut)
{
    if (!linker) {
        if (errOut)
            *errOut = QStringLiteral("missing Wasmtime linker");
        return false;
    }
    for (uint32_t i = 0; i < kOsmImportCount; ++i) {
        const OsmImportDef& def = kOsmImports[i];
        wasm_functype_t* ft = def.makeType();
        if (!ft) {
            if (errOut)
                *errOut = QStringLiteral("failed to build type for import osm.%1").arg(QLatin1String(def.symbol));
            return false;
        }
        wasmtime_error_t* err = wasmtime_linker_define_func_unchecked(
            linker, "osm", 3, def.symbol, std::strlen(def.symbol), ft, def.cb, nullptr, nullptr);
        wasm_functype_delete(ft);
        if (err) {
            wasm_name_t msg = WASM_EMPTY_VEC;
            wasmtime_error_message(err, &msg);
            wasmtime_error_delete(err);
            int len = int(msg.size);
            while (len > 0 && msg.data && msg.data[len - 1] == '\0')
                --len;
            if (errOut) {
                *errOut = QStringLiteral("failed to define import osm.%1: %2")
                              .arg(QLatin1String(def.symbol),
                                   msg.data ? QString::fromUtf8(msg.data, len) : QStringLiteral("unknown error"));
            }
            wasm_name_delete(&msg);
            return false;
        }
    }
    return true;
}

bool isKnownOsmImport(const char* name)
{
    if (!name)
        return false;
    for (uint32_t i = 0; i < kOsmImportCount; ++i) {
        if (std::strcmp(kOsmImports[i].symbol, name) == 0)
            return true;
    }
    return false;
}

} // namespace mods
