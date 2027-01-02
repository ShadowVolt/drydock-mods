// SPDX-License-Identifier: MIT
// Native Wayland pointer lock and relative motion support for OpenShores on Linux.
// Dynamically loads libwayland-client.so.0 via RTLD_NOLOAD so drydockclient.so adds zero DT_NEEDED dependencies.
#pragma once

#include <QMetaObject>
#include <QPointer>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

class QObject;
class QWidget;

namespace wayland_mouse {

// Thread-safe 24.8 wl_fixed_t sub-pixel delta accumulator.
// GUI thread feeds unaccelerated relative deltas via addFixed() (or clears via reset());
// the simulation thread consumes integer steps lock-free via take().
class Accumulator
{
public:
    void addFixed(int32_t dxFixed, int32_t dyFixed);
    void take(int* outX, int* outY);
    void reset();

private:
    std::mutex m_remMutex;
    double m_remX = 0.0;
    double m_remY = 0.0;
    std::atomic<int> m_pendingX{0};
    std::atomic<int> m_pendingY{0};
};

#ifdef __linux__

struct WlProxy;
struct WlDisplay;
struct WlInterface;

// Manages zwp_pointer_constraints_v1 pointer locking and zwp_relative_pointer_v1 motion
// over QtWayland's live wl_display/wl_seat/wl_pointer/wl_surface handles.
class Controller
{
public:
    using LogFn = std::function<void(const QString&)>;

    explicit Controller(LogFn log = {});
    ~Controller();

    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;

    // Binds Wayland globals if running on the Qt Wayland QPA plugin.
    // Returns false and logs one diagnostic line when Wayland or required globals are unavailable.
    bool init();

    // True when required Wayland protocols and native resources are ready.
    bool available() const { return m_available; }

    // Lock-free: true while the compositor currently holds the pointer lock.
    bool isLocked() const { return m_locked.load(std::memory_order_acquire); }

    // Requests a persistent pointer lock and relative motion listener for view's top-level surface.
    // GUI thread only.
    bool lockForWidget(QWidget* view);

    // Releases any active lock and resets pending deltas.
    // Safe to call when unlocked or from event filter callbacks. GUI thread only.
    void unlock();

    // Atomically consumes accumulated whole-pixel deltas. Safe to call from any thread.
    void takeDelta(int* outX, int* outY);

    // Releases any lock, destroys protocol proxies owned by this controller, and closes the dlopen handle.
    void shutdown();

private:
    struct WaylandApi
    {
        WlProxy* (*proxyMarshalConstructor)(WlProxy* proxy, uint32_t opcode, const WlInterface* interface, ...) = nullptr;
        WlProxy* (*proxyMarshalConstructorVersioned)(WlProxy* proxy, uint32_t opcode, const WlInterface* interface,
                                                     uint32_t version, ...) = nullptr;
        void (*proxyMarshal)(WlProxy* proxy, uint32_t opcode, ...) = nullptr;
        int (*proxyAddListener)(WlProxy* proxy, void (**implementation)(void), void* data) = nullptr;
        void (*proxyDestroy)(WlProxy* proxy) = nullptr;
        int (*displayRoundtrip)(WlDisplay* display) = nullptr;
        int (*displayFlush)(WlDisplay* display) = nullptr; // optional
        const WlInterface* registryInterface = nullptr;
        const WlInterface* surfaceInterface = nullptr;
        const WlInterface* pointerInterface = nullptr;
        const WlInterface* regionInterface = nullptr;
    };

    bool loadApi();
    void logLine(const QString& line);
    void sendCursorHint(WlProxy* lockedPtr, QWidget* view, QWidget* window);
    void unlockInternal(bool widgetDestroying);

    static void onRegistryGlobal(void* data, WlProxy* registry, uint32_t name, const char* interface, uint32_t version);
    static void onRegistryGlobalRemove(void* data, WlProxy* registry, uint32_t name);
    static void onLocked(void* data, WlProxy* lockedPointer);
    static void onUnlocked(void* data, WlProxy* lockedPointer);
    static void onRelativeMotion(void* data, WlProxy* relPointer,
                                 uint32_t utimeHi, uint32_t utimeLo,
                                 int32_t dx, int32_t dy,
                                 int32_t dxUnaccel, int32_t dyUnaccel);

    LogFn m_log;
    void* m_wlHandle = nullptr;
    WaylandApi m_api{};
    WlDisplay* m_display = nullptr;
    WlProxy* m_seat = nullptr;
    WlProxy* m_pointer = nullptr;
    WlProxy* m_registry = nullptr;
    WlProxy* m_constraints = nullptr;
    WlProxy* m_relManager = nullptr;
    uint32_t m_constraintsName = 0;
    uint32_t m_relManagerName = 0;

    WlProxy* m_lockedPtr = nullptr;
    WlProxy* m_relPtr = nullptr;
    QPointer<QWidget> m_lockedView;
    QPointer<QWidget> m_lockedWindow;
    QMetaObject::Connection m_viewDestroyedConn;
    std::unique_ptr<QObject> m_filter;

    bool m_available = false;
    std::atomic<bool> m_locked{false};
    std::atomic<bool> m_lockPending{false};
    Accumulator m_acc;
};

#endif // __linux__

} // namespace wayland_mouse
