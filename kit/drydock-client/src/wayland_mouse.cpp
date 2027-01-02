// SPDX-License-Identifier: MIT
// Native Wayland pointer lock and relative motion support for OpenShores on Linux.
//
// The static wl_interface tables below describe the wire ABI of two MIT-licensed
// wayland-protocols unstable specifications:
//
//   pointer-constraints-unstable-v1.xml
//     Copyright (c) 2014 Jonas Adahl
//     Copyright (c) 2015 Red Hat Inc.
//   relative-pointer-unstable-v1.xml
//     Copyright (c) 2014 Jonas Adahl
//     Copyright (c) 2015 Red Hat Inc.
//
// Both are distributed under the MIT ("Expat") License.
#include "wayland_mouse.h"

#include <QByteArray>
#include <QEvent>
#include <QGuiApplication>
#include <QObject>
#include <QPoint>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <limits>

namespace wayland_mouse {

namespace {

constexpr double kWlFixedScale = 1.0 / 256.0;

int32_t wlFixedFromDouble(double d)
{
    const double scaled = std::round(d * 256.0);
    const double clamped = std::clamp(scaled, double(std::numeric_limits<int32_t>::min()),
                                      double(std::numeric_limits<int32_t>::max()));
    return int32_t(clamped);
}

int takeWholeStep(double& rem)
{
    const double whole = std::trunc(rem);
    const double maxInt = double(std::numeric_limits<int>::max() / 2);
    const double minInt = double(std::numeric_limits<int>::min() / 2);
    const double clamped = std::clamp(whole, minInt, maxInt);
    const int step = int(clamped);
    rem -= double(step);
    return step;
}

} // namespace

void Accumulator::addFixed(int32_t dxFixed, int32_t dyFixed)
{
    std::lock_guard<std::mutex> lock(m_remMutex);
    m_remX += double(dxFixed) * kWlFixedScale;
    m_remY += double(dyFixed) * kWlFixedScale;
    const int stepX = takeWholeStep(m_remX);
    const int stepY = takeWholeStep(m_remY);
    if (stepX != 0)
        m_pendingX.fetch_add(stepX, std::memory_order_release);
    if (stepY != 0)
        m_pendingY.fetch_add(stepY, std::memory_order_release);
}

void Accumulator::take(int* outX, int* outY)
{
    const int dx = m_pendingX.exchange(0, std::memory_order_acq_rel);
    const int dy = m_pendingY.exchange(0, std::memory_order_acq_rel);
    if (outX)
        *outX = dx;
    if (outY)
        *outY = dy;
}

void Accumulator::reset()
{
    std::lock_guard<std::mutex> lock(m_remMutex);
    m_remX = 0.0;
    m_remY = 0.0;
    m_pendingX.store(0, std::memory_order_release);
    m_pendingY.store(0, std::memory_order_release);
}

#ifdef __linux__

// Matches Wayland's wl_message and wl_interface layout from wayland-util.h.
struct WlMessage
{
    const char* name;
    const char* signature;
    const WlInterface** types;
};

struct WlInterface
{
    const char* name;
    int version;
    int method_count;
    const WlMessage* methods;
    int event_count;
    const WlMessage* events;
};

namespace {

// Wayland protocol opcodes and enum values (core + unstable v1 specs).
constexpr uint32_t kWlDisplayGetRegistry = 1;
constexpr uint32_t kWlRegistryBind = 0;

constexpr uint32_t kPointerConstraintsDestroy = 0;
constexpr uint32_t kPointerConstraintsLockPointer = 1;
constexpr uint32_t kLifetimePersistent = 2;

constexpr uint32_t kLockedPointerDestroy = 0;
constexpr uint32_t kLockedPointerSetCursorPositionHint = 1;

constexpr uint32_t kRelativePointerManagerDestroy = 0;
constexpr uint32_t kRelativePointerManagerGetRelativePointer = 1;

constexpr uint32_t kRelativePointerDestroy = 0;

// Listener ABI tables (function pointers match wayland-scanner output).
struct WlRegistryListener
{
    void (*global)(void* data, WlProxy* registry, uint32_t name, const char* interface, uint32_t version);
    void (*global_remove)(void* data, WlProxy* registry, uint32_t name);
};

struct ZwpLockedPointerV1Listener
{
    void (*locked)(void* data, WlProxy* lockedPointer);
    void (*unlocked)(void* data, WlProxy* lockedPointer);
};

struct ZwpRelativePointerV1Listener
{
    void (*relative_motion)(void* data, WlProxy* relPointer,
                            uint32_t utimeHi, uint32_t utimeLo,
                            int32_t dx, int32_t dy,
                            int32_t dxUnaccel, int32_t dyUnaccel);
};

// Message type arrays; core interface slots are populated from dlsym in initProtocolTypes().
const WlInterface* kNullTypes[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
const WlInterface* s_regionTypes[1] = {nullptr};
const WlInterface* s_lockPointerTypes[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
const WlInterface* s_confinePointerTypes[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
const WlInterface* s_getRelativePointerTypes[2] = {nullptr, nullptr};

extern const WlInterface kZwpLockedPointerV1Interface;
extern const WlInterface kZwpConfinedPointerV1Interface;
extern const WlInterface kZwpRelativePointerV1Interface;

const WlMessage kLockedPointerRequests[] = {
    {"destroy", "", kNullTypes},
    {"set_cursor_position_hint", "ff", kNullTypes},
    {"set_region", "?o", s_regionTypes},
};

const WlMessage kLockedPointerEvents[] = {
    {"locked", "", kNullTypes},
    {"unlocked", "", kNullTypes},
};

const WlInterface kZwpLockedPointerV1Interface = {
    "zwp_locked_pointer_v1", 1,
    3, kLockedPointerRequests,
    2, kLockedPointerEvents,
};

const WlMessage kConfinedPointerRequests[] = {
    {"destroy", "", kNullTypes},
    {"set_region", "?o", s_regionTypes},
};

const WlMessage kConfinedPointerEvents[] = {
    {"confined", "", kNullTypes},
    {"unconfined", "", kNullTypes},
};

const WlInterface kZwpConfinedPointerV1Interface = {
    "zwp_confined_pointer_v1", 1,
    2, kConfinedPointerRequests,
    2, kConfinedPointerEvents,
};

const WlMessage kPointerConstraintsRequests[] = {
    {"destroy", "", kNullTypes},
    {"lock_pointer", "noo?ou", s_lockPointerTypes},
    {"confine_pointer", "noo?ou", s_confinePointerTypes},
};

const WlInterface kZwpPointerConstraintsV1Interface = {
    "zwp_pointer_constraints_v1", 1,
    3, kPointerConstraintsRequests,
    0, nullptr,
};

const WlMessage kRelativePointerEvents[] = {
    {"relative_motion", "uuffff", kNullTypes},
};

const WlMessage kRelativePointerRequests[] = {
    {"destroy", "", kNullTypes},
};

const WlInterface kZwpRelativePointerV1Interface = {
    "zwp_relative_pointer_v1", 1,
    1, kRelativePointerRequests,
    1, kRelativePointerEvents,
};

const WlMessage kRelativePointerManagerRequests[] = {
    {"destroy", "", kNullTypes},
    {"get_relative_pointer", "no", s_getRelativePointerTypes},
};

const WlInterface kZwpRelativePointerManagerV1Interface = {
    "zwp_relative_pointer_manager_v1", 1,
    2, kRelativePointerManagerRequests,
    0, nullptr,
};

void initProtocolTypes(const WlInterface* surfaceIface, const WlInterface* pointerIface, const WlInterface* regionIface)
{
    s_regionTypes[0] = regionIface;

    s_lockPointerTypes[0] = &kZwpLockedPointerV1Interface;
    s_lockPointerTypes[1] = surfaceIface;
    s_lockPointerTypes[2] = pointerIface;
    s_lockPointerTypes[3] = regionIface;
    s_lockPointerTypes[4] = nullptr;

    s_confinePointerTypes[0] = &kZwpConfinedPointerV1Interface;
    s_confinePointerTypes[1] = surfaceIface;
    s_confinePointerTypes[2] = pointerIface;
    s_confinePointerTypes[3] = regionIface;
    s_confinePointerTypes[4] = nullptr;

    s_getRelativePointerTypes[0] = &kZwpRelativePointerV1Interface;
    s_getRelativePointerTypes[1] = pointerIface;
}

// QPlatformNativeInterface virtual table slot indices measured on Qt 5.15.3 libQt5Gui.so.5 / libQt5XcbQpa.so.5.
// Calling through the vtable avoids importing Qt_5_PRIVATE_API symbols or requiring qtbase5-private-dev.
constexpr int kPniSlotResourceForIntegration = 12;
constexpr int kPniSlotResourceForWindow = 15;

void* pniResourceForIntegration(const QByteArray& name)
{
    auto* pni = QGuiApplication::platformNativeInterface();
    if (!pni)
        return nullptr;
    using Fn = void* (*)(void* self, const QByteArray& resource);
    auto** vtable = *reinterpret_cast<void***>(pni);
    if (!vtable || !vtable[kPniSlotResourceForIntegration])
        return nullptr;
    return reinterpret_cast<Fn>(vtable[kPniSlotResourceForIntegration])(pni, name);
}

void* pniResourceForWindow(const QByteArray& name, QWindow* window)
{
    if (!window)
        return nullptr;
    auto* pni = QGuiApplication::platformNativeInterface();
    if (!pni)
        return nullptr;
    using Fn = void* (*)(void* self, const QByteArray& resource, QWindow* win);
    auto** vtable = *reinterpret_cast<void***>(pni);
    if (!vtable || !vtable[kPniSlotResourceForWindow])
        return nullptr;
    return reinterpret_cast<Fn>(vtable[kPniSlotResourceForWindow])(pni, name, window);
}

class LockEventFilter final : public QObject
{
public:
    explicit LockEventFilter(std::function<void(bool destroying)> onRelease)
        : m_onRelease(std::move(onRelease))
    {}

protected:
    bool eventFilter(QObject* obj, QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::FocusOut:
        case QEvent::WindowDeactivate:
        case QEvent::Hide:
        case QEvent::Close:
            m_onRelease(false);
            break;
        case QEvent::Destroy:
            m_onRelease(true);
            break;
        default:
            break;
        }
        return QObject::eventFilter(obj, event);
    }

private:
    std::function<void(bool)> m_onRelease;
};

template <typename T>
bool loadSym(void* handle, const char* name, T* out)
{
    void* p = dlsym(handle, name);
    if (!p)
        return false;
    *out = reinterpret_cast<T>(p);
    return true;
}

} // namespace

Controller::Controller(LogFn log)
    : m_log(std::move(log))
{}

Controller::~Controller()
{
    shutdown();
}

void Controller::logLine(const QString& line)
{
    if (m_log)
        m_log(line);
}

bool Controller::loadApi()
{
    m_wlHandle = dlopen("libwayland-client.so.0", RTLD_NOLOAD | RTLD_NOW);
    if (!m_wlHandle) {
        logLine(QStringLiteral("waylandMouseLook: libwayland-client.so.0 is not loaded; staying inactive"));
        return false;
    }
    WaylandApi api{};
    const bool ok = loadSym(m_wlHandle, "wl_proxy_marshal_constructor", &api.proxyMarshalConstructor) &&
                    loadSym(m_wlHandle, "wl_proxy_marshal_constructor_versioned", &api.proxyMarshalConstructorVersioned) &&
                    loadSym(m_wlHandle, "wl_proxy_marshal", &api.proxyMarshal) &&
                    loadSym(m_wlHandle, "wl_proxy_add_listener", &api.proxyAddListener) &&
                    loadSym(m_wlHandle, "wl_proxy_destroy", &api.proxyDestroy) &&
                    loadSym(m_wlHandle, "wl_display_roundtrip", &api.displayRoundtrip) &&
                    loadSym(m_wlHandle, "wl_registry_interface", &api.registryInterface) &&
                    loadSym(m_wlHandle, "wl_surface_interface", &api.surfaceInterface) &&
                    loadSym(m_wlHandle, "wl_pointer_interface", &api.pointerInterface) &&
                    loadSym(m_wlHandle, "wl_region_interface", &api.regionInterface);
    // Optional flush keeps unlock responsive without failing on minimal loaders.
    loadSym(m_wlHandle, "wl_display_flush", &api.displayFlush);
    if (!ok) {
        logLine(QStringLiteral("waylandMouseLook: required libwayland-client symbols missing; staying inactive"));
        dlclose(m_wlHandle);
        m_wlHandle = nullptr;
        return false;
    }
    m_api = api;
    initProtocolTypes(api.surfaceInterface, api.pointerInterface, api.regionInterface);
    return true;
}

void Controller::onRegistryGlobal(void* data, WlProxy* registry, uint32_t name, const char* interface, uint32_t version)
{
    auto* self = static_cast<Controller*>(data);
    if (!self || !interface)
        return;
    if (std::strcmp(interface, kZwpPointerConstraintsV1Interface.name) == 0 && !self->m_constraints) {
        if (version == 0)
            return;
        const uint32_t bindVer = std::min<uint32_t>(version, 1u);
        self->m_constraints = self->m_api.proxyMarshalConstructorVersioned(
            registry, kWlRegistryBind, &kZwpPointerConstraintsV1Interface, bindVer,
            name, kZwpPointerConstraintsV1Interface.name, bindVer, nullptr);
        if (self->m_constraints)
            self->m_constraintsName = name;
    } else if (std::strcmp(interface, kZwpRelativePointerManagerV1Interface.name) == 0 && !self->m_relManager) {
        if (version == 0)
            return;
        const uint32_t bindVer = std::min<uint32_t>(version, 1u);
        self->m_relManager = self->m_api.proxyMarshalConstructorVersioned(
            registry, kWlRegistryBind, &kZwpRelativePointerManagerV1Interface, bindVer,
            name, kZwpRelativePointerManagerV1Interface.name, bindVer, nullptr);
        if (self->m_relManager)
            self->m_relManagerName = name;
    }
}

void Controller::onRegistryGlobalRemove(void* data, WlProxy*, uint32_t name)
{
    auto* self = static_cast<Controller*>(data);
    if (!self)
        return;
    if (self->m_constraints && name == self->m_constraintsName) {
        self->unlock();
        self->m_api.proxyMarshal(self->m_constraints, kPointerConstraintsDestroy);
        self->m_api.proxyDestroy(self->m_constraints);
        self->m_constraints = nullptr;
        self->m_constraintsName = 0;
        self->m_available = false;
    } else if (self->m_relManager && name == self->m_relManagerName) {
        self->unlock();
        self->m_api.proxyMarshal(self->m_relManager, kRelativePointerManagerDestroy);
        self->m_api.proxyDestroy(self->m_relManager);
        self->m_relManager = nullptr;
        self->m_relManagerName = 0;
        self->m_available = false;
    }
}

void Controller::onLocked(void* data, WlProxy*)
{
    auto* self = static_cast<Controller*>(data);
    if (!self)
        return;
    self->m_lockPending.store(false, std::memory_order_release);
    self->m_locked.store(true, std::memory_order_release);
    if (self->m_lockedPtr && self->m_lockedView && self->m_lockedWindow)
        self->sendCursorHint(self->m_lockedPtr, self->m_lockedView, self->m_lockedWindow);
}

void Controller::onUnlocked(void* data, WlProxy*)
{
    auto* self = static_cast<Controller*>(data);
    if (!self)
        return;
    self->m_lockPending.store(false, std::memory_order_release);
    self->m_locked.store(false, std::memory_order_release);
    self->m_acc.reset();
}

void Controller::onRelativeMotion(void* data, WlProxy*,
                                  uint32_t, uint32_t,
                                  int32_t, int32_t,
                                  int32_t dxUnaccel, int32_t dyUnaccel)
{
    auto* self = static_cast<Controller*>(data);
    if (!self || !self->m_locked.load(std::memory_order_acquire))
        return;
    self->m_acc.addFixed(dxUnaccel, dyUnaccel);
}

bool Controller::init()
{
    if (m_available)
        return true;
    if (!qGuiApp) {
        logLine(QStringLiteral("waylandMouseLook: no QGuiApplication; staying inactive"));
        return false;
    }
    const QString platform = QGuiApplication::platformName();
    if (!platform.startsWith(QStringLiteral("wayland"), Qt::CaseInsensitive)) {
        logLine(QStringLiteral("waylandMouseLook: platform is '%1', not Wayland; staying inactive").arg(platform));
        return false;
    }
    if (!loadApi())
        return false;

    m_display = static_cast<WlDisplay*>(pniResourceForIntegration(QByteArrayLiteral("wl_display")));
    m_seat = static_cast<WlProxy*>(pniResourceForIntegration(QByteArrayLiteral("wl_seat")));
    m_pointer = static_cast<WlProxy*>(pniResourceForIntegration(QByteArrayLiteral("wl_pointer")));
    if (!m_display || !m_seat) {
        logLine(QStringLiteral("waylandMouseLook: QtWayland native resources missing (wl_display=%1 wl_seat=%2); staying inactive")
                    .arg(m_display ? QStringLiteral("ok") : QStringLiteral("null"))
                    .arg(m_seat ? QStringLiteral("ok") : QStringLiteral("null")));
        shutdown();
        return false;
    }
    if (!m_pointer)
        logLine(QStringLiteral("waylandMouseLook: wl_pointer not exposed yet; will retry lazily on lock"));

    m_registry = m_api.proxyMarshalConstructor(
        reinterpret_cast<WlProxy*>(m_display), kWlDisplayGetRegistry, m_api.registryInterface, nullptr);
    if (!m_registry) {
        logLine(QStringLiteral("waylandMouseLook: wl_display.get_registry failed; staying inactive"));
        shutdown();
        return false;
    }
    static const WlRegistryListener kRegistryListener = {
        &Controller::onRegistryGlobal,
        &Controller::onRegistryGlobalRemove,
    };
    m_api.proxyAddListener(m_registry, reinterpret_cast<void (**)(void)>(const_cast<WlRegistryListener*>(&kRegistryListener)), this);
    m_api.displayRoundtrip(m_display);

    if (!m_constraints || !m_relManager) {
        logLine(QStringLiteral("waylandMouseLook: compositor lacks %1; staying inactive")
                    .arg(!m_constraints && !m_relManager
                             ? QStringLiteral("zwp_pointer_constraints_v1 and zwp_relative_pointer_manager_v1")
                             : (!m_constraints ? QStringLiteral("zwp_pointer_constraints_v1")
                                               : QStringLiteral("zwp_relative_pointer_manager_v1"))));
        shutdown();
        return false;
    }

    m_available = true;
    return true;
}

void Controller::sendCursorHint(WlProxy* lockedPtr, QWidget* view, QWidget* window)
{
    if (!lockedPtr || !view || !window || view->window() != window)
        return;
    const QPoint center = view->mapTo(window, view->rect().center());
    m_api.proxyMarshal(lockedPtr, kLockedPointerSetCursorPositionHint,
                       wlFixedFromDouble(double(center.x())),
                       wlFixedFromDouble(double(center.y())));
}

bool Controller::lockForWidget(QWidget* view)
{
    if (!m_available || !view)
        return false;
    if (m_lockedPtr) {
        if (m_lockedView == view &&
            (m_locked.load(std::memory_order_acquire) || m_lockPending.load(std::memory_order_acquire)))
            return true;
        unlock();
    }

    QWidget* top = view->window();
    QWindow* win = top ? top->windowHandle() : nullptr;
    if (!win)
        return false;

    auto* surface = static_cast<WlProxy*>(pniResourceForWindow(QByteArrayLiteral("surface"), win));
    auto* pointer = static_cast<WlProxy*>(pniResourceForIntegration(QByteArrayLiteral("wl_pointer")));
    if (!surface || !pointer)
        return false;
    m_pointer = pointer;

    WlProxy* lockedPtr = m_api.proxyMarshalConstructor(
        m_constraints, kPointerConstraintsLockPointer, &kZwpLockedPointerV1Interface,
        nullptr, surface, pointer, nullptr, kLifetimePersistent);
    if (!lockedPtr)
        return false;

    static const ZwpLockedPointerV1Listener kLockedListener = {
        &Controller::onLocked,
        &Controller::onUnlocked,
    };
    m_api.proxyAddListener(lockedPtr, reinterpret_cast<void (**)(void)>(const_cast<ZwpLockedPointerV1Listener*>(&kLockedListener)), this);

    WlProxy* relPtr = m_api.proxyMarshalConstructor(
        m_relManager, kRelativePointerManagerGetRelativePointer, &kZwpRelativePointerV1Interface,
        nullptr, pointer);
    if (!relPtr) {
        m_api.proxyMarshal(lockedPtr, kLockedPointerDestroy);
        m_api.proxyDestroy(lockedPtr);
        return false;
    }

    static const ZwpRelativePointerV1Listener kRelativeListener = {
        &Controller::onRelativeMotion,
    };
    m_api.proxyAddListener(relPtr, reinterpret_cast<void (**)(void)>(const_cast<ZwpRelativePointerV1Listener*>(&kRelativeListener)), this);

    m_acc.reset();
    m_lockedPtr = lockedPtr;
    m_relPtr = relPtr;
    m_lockedView = view;
    m_lockedWindow = top;
    m_lockPending.store(true, std::memory_order_release);

    if (!m_filter) {
        m_filter = std::make_unique<LockEventFilter>([this](bool destroying) {
            unlockInternal(destroying);
        });
    }
    view->installEventFilter(m_filter.get());
    if (top && top != view)
        top->installEventFilter(m_filter.get());
    m_viewDestroyedConn = QObject::connect(view, &QObject::destroyed, m_filter.get(),
                                           [this](QObject*) { unlockInternal(true); });

    if (m_api.displayFlush && m_display)
        m_api.displayFlush(m_display);
    return true;
}

void Controller::unlockInternal(bool widgetDestroying)
{
    if (!m_lockedPtr && !m_relPtr && !m_lockedView && !m_lockedWindow &&
        !m_locked.load(std::memory_order_acquire) && !m_lockPending.load(std::memory_order_acquire))
        return;

    m_lockPending.store(false, std::memory_order_release);
    m_locked.store(false, std::memory_order_release);

    QPointer<QWidget> view = m_lockedView;
    QPointer<QWidget> win = m_lockedWindow;
    m_lockedView = nullptr;
    m_lockedWindow = nullptr;

    if (m_viewDestroyedConn) {
        QObject::disconnect(m_viewDestroyedConn);
        m_viewDestroyedConn = {};
    }
    if (m_filter) {
        if (view)
            view->removeEventFilter(m_filter.get());
        if (win && win != view)
            win->removeEventFilter(m_filter.get());
    }

    WlProxy* lockedPtr = m_lockedPtr;
    WlProxy* relPtr = m_relPtr;
    m_lockedPtr = nullptr;
    m_relPtr = nullptr;

    // Per pointer-constraints-unstable-v1, set_cursor_position_hint is double-buffered and only
    // takes effect on wl_surface.commit; omit it here before destroy so no dead request is sent.
    if (lockedPtr) {
        m_api.proxyMarshal(lockedPtr, kLockedPointerDestroy);
        m_api.proxyDestroy(lockedPtr);
    }
    if (relPtr) {
        m_api.proxyMarshal(relPtr, kRelativePointerDestroy);
        m_api.proxyDestroy(relPtr);
    }

    m_acc.reset();
    if (m_api.displayFlush && m_display)
        m_api.displayFlush(m_display);
    Q_UNUSED(widgetDestroying);
}

void Controller::unlock()
{
    unlockInternal(false);
}

void Controller::takeDelta(int* outX, int* outY)
{
    m_acc.take(outX, outY);
}

void Controller::shutdown()
{
    unlockInternal(true);
    m_filter.reset();

    if (m_constraints) {
        m_api.proxyMarshal(m_constraints, kPointerConstraintsDestroy);
        m_api.proxyDestroy(m_constraints);
        m_constraints = nullptr;
        m_constraintsName = 0;
    }
    if (m_relManager) {
        m_api.proxyMarshal(m_relManager, kRelativePointerManagerDestroy);
        m_api.proxyDestroy(m_relManager);
        m_relManager = nullptr;
        m_relManagerName = 0;
    }
    if (m_registry) {
        m_api.proxyDestroy(m_registry);
        m_registry = nullptr;
    }

    m_display = nullptr;
    m_seat = nullptr;
    m_pointer = nullptr;
    m_available = false;
    m_api = WaylandApi{};

    if (m_wlHandle) {
        dlclose(m_wlHandle);
        m_wlHandle = nullptr;
    }
}

#endif // __linux__

} // namespace wayland_mouse
