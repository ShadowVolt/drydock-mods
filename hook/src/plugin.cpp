// SPDX-License-Identifier: MIT
#include "plugin.h"

#include "core/binding.h"
#include "core/coexist.h"
#include "core/swap.h"
#ifdef DRYDOCK_LOOK
#include "core/testlook.h"
#include "core/testpicture.h"
#else
#include "core/mixins.h"
#include "game/calls.h"
#include "game/crew.h"
#include "game/names.h"
#include "game/scene_place.h"
#include "game/world_nav.h"
#include "mods/route_log.h"
#include "mods/loader.h"
#include "ui/ingame_settings.h"
#include <QApplication>
#endif

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <vector>
#include "os/os.h"

namespace {

// The hook's own folder: DRYDOCK_MODS_DIR, or %LOCALAPPDATA%\Drydock\mods (Windows) / $XDG_DATA_HOME/drydock/mods (Linux).
QString modsDir()
{
    const QString own = QDir::fromNativeSeparators(qEnvironmentVariable("DRYDOCK_MODS_DIR"));
    if (!own.isEmpty())
        return QDir::isAbsolutePath(own) ? QDir::cleanPath(own) : QString();
#ifdef _WIN32
    const QString local = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
    return QDir::isAbsolutePath(local) ? QDir(local).filePath(QStringLiteral("Drydock/mods")) : QString();
#else
    const QString xdg = QDir::fromNativeSeparators(qEnvironmentVariable("XDG_DATA_HOME"));
    if (QDir::isAbsolutePath(xdg))
        return QDir(xdg).filePath(QStringLiteral("drydock/mods"));
    const QString home = QDir::fromNativeSeparators(qEnvironmentVariable("HOME"));
    return QDir::isAbsolutePath(home) ? QDir(home).filePath(QStringLiteral(".local/share/drydock/mods")) : QString();
#endif
}

#ifndef DRYDOCK_LOOK
QDir resolveModsRoot(const QDir& base)
{
    const QDir nested(base.filePath(QStringLiteral("mods")));
    if (nested.exists())
        return nested;
    const QFileInfoList children = base.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& child : children) {
        if (QFile::exists(QDir(child.absoluteFilePath()).filePath(QStringLiteral("mod.json"))))
            return base;
    }
    return nested;
}

template <class T> T readAt(const void* object, int offset)
{
    T v;
    std::memcpy(&v, static_cast<const char*>(object) + offset, sizeof v);
    return v;
}

bool isPlace(const double m[16])
{
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(m[i]))
            return false;
    return std::fabs(m[3]) < 1e-6 && std::fabs(m[7]) < 1e-6 && std::fabs(m[11]) < 1e-6 && std::fabs(m[15] - 1) < 1e-6;
}

bool isFinite16(const double m[16])
{
    return std::all_of(m, m + 16, [](double d) { return std::isfinite(d); });
}

// Exact binary layout of AuGLLight (OpenShoresMain augllight.h:30-45, verified in Win 2.0.9/2.0.9.1/2.0.9.6 & Linux 2.0.9.6).
struct GameAuGLLight
{
    quint32 atomId;
    quint8 enabled;
    quint8 pad0[3];
    float kL;
    float kQ;
    float r, g, b, a;
    double pos[3];
    float cosOuter;
    float cosInner;
    double dir[3];
    qint32 role; // 9 == AuGLLight::Effect
    qint32 pad1;
};
static_assert(sizeof(GameAuGLLight) == 0x60, "AuGLLight size mismatch");
static_assert(offsetof(GameAuGLLight, enabled) == 0x04, "AuGLLight::m_bEnabled offset");
static_assert(offsetof(GameAuGLLight, kL) == 0x08, "AuGLLight::m_kL offset");
static_assert(offsetof(GameAuGLLight, r) == 0x10, "AuGLLight::m_ColorR offset");
static_assert(offsetof(GameAuGLLight, pos) == 0x20, "AuGLLight::m_Position offset");
static_assert(offsetof(GameAuGLLight, cosOuter) == 0x38, "AuGLLight::m_cosOuter offset");
static_assert(offsetof(GameAuGLLight, dir) == 0x40, "AuGLLight::m_Direction offset");
static_assert(offsetof(GameAuGLLight, role) == 0x58, "AuGLLight::m_Role offset");

void mulColMajorToRowMajor(const double proj[16], const double model[16], double out[16])
{
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
                sum += proj[k * 4 + row] * model[col * 4 + k];
            out[row * 4 + col] = sum;
        }
}

void mulColMajor4(const double proj[16], const double model[16], double out[16])
{
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
                sum += proj[k * 4 + row] * model[col * 4 + k];
            out[col * 4 + row] = sum;
        }
}

void eyeFromModelCol(const double model[16], float outEye[3])
{
    outEye[0] = float(-(model[0] * model[12] + model[1] * model[13] + model[2] * model[14]));
    outEye[1] = float(-(model[4] * model[12] + model[5] * model[13] + model[6] * model[14]));
    outEye[2] = float(-(model[8] * model[12] + model[9] * model[13] + model[10] * model[14]));
}

bool isModalUiOpen()
{
    return qobject_cast<QApplication*>(QCoreApplication::instance()) && QApplication::activeModalWidget() != nullptr;
}

class ModsHook;

struct ModsRenderLast
{
    using Function = void (*)(void*, const double*, void*, void*, const void*, void*, void*, void*, void*, void*, void*);
    static Function game;
    static ModsHook* owner;
    static bool first;
    static void call(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom,
                     void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6);
};
ModsRenderLast::Function ModsRenderLast::game = nullptr;
ModsHook* ModsRenderLast::owner = nullptr;
bool ModsRenderLast::first = false;

struct ModsBuildingRenderLast
{
    using Function = void (*)(void*, const double*, void*, void*, const void*, void*, void*, void*, void*, void*, void*);
    static Function game;
    static ModsHook* owner;
    static void call(void* bd, const double* projection, void* info, void* matrices, const void* sceneAtom,
                     void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6);
};
ModsBuildingRenderLast::Function ModsBuildingRenderLast::game = nullptr;
ModsHook* ModsBuildingRenderLast::owner = nullptr;

struct DetourHooks
{
    using InitGlFn = void (*)(void*, unsigned int);
    using GetLightsFn = void (*)(const void*, const void*, const double*, void*, void*);
    using InteriorAmbFn = void (*)(const void*, const QString*, float*, float*, float*, bool*);
    using RenderAudioFn = void (*)(void*, const void*, const double*, void*, float);
    using CreateDevFn = void (*)(void*, void*);
    using RenderScShaderFn = void (*)(void*, void*, void*, const double*, const void*);
    using AtomRenderScFn = void (*)(void*, const double*, void*, void*, const void*, void*, void*, void*, void*, void*, void*, int);
    using EndSunShadowFn = void (*)(void*, const void*, const void*);
    using EndLightShadowFn = void (*)(void*, const void*);
    using WorldShadowDepthFn = void (*)(void*, void*, void*, const void*, void*);
    using RenderInteractPromptFn = void (*)(void*);
    using SetRenderLightsFn = void (*)(void*, void*, const void*, const void*, float);

    static InitGlFn origInitGl;
    static GetLightsFn origGetLights;
    static InteriorAmbFn origInteriorAmb;
    static RenderAudioFn origRenderAudio;
    static CreateDevFn origCreateDev;
    static CreateDevFn origBdCreateDev;
    static RenderScShaderFn origRenderScShader;
    static AtomRenderScFn origAtomRenderSc;
    static EndSunShadowFn origEndSunShadow;
    static EndLightShadowFn origEndLightShadow;
    static WorldShadowDepthFn origGlobeShadowDepth;
    static WorldShadowDepthFn origRingShadowDepth;
    static RenderInteractPromptFn origRenderInteractPrompt;
    static SetRenderLightsFn origSetRenderLights;

    static void hookInitGl(void* self, unsigned int maxLights);
    static void hookGetLights(const void* ship, const void* person, const double* model, void* suns, void* lights);
    static void hookInteriorAmb(const void* ship, const QString* roomName, float* r, float* g, float* b, bool* sunsBlocked);
    static void hookRenderAudio(void* ship, const void* sceneAtom, const double* model, void* al, float fade);
    static void hookCreateDev(void* ship, void* ari);
    static void hookBdCreateDev(void* bd, void* ari);
    static void hookRenderScShader(void* ship, void* shader, void* ari, const double* model, const void* sceneAtom);
    static void hookAtomRenderSc(void* atom, const double* projection, void* ari, void* matrices, const void* sceneAtom,
                                 void* s1, void* s2, void* s3, void* s4, void* s5, void* s6, int pass);
    static void hookEndSunShadow(void* glsl, const void* cascadesA, const void* cascadesB);
    static void hookEndLightShadow(void* glsl, const void* lightShadows);
    static void hookGlobeShadowDepth(void* globe, void* ari, void* matrices, const void* sceneAtom, void* passData);
    static void hookRingShadowDepth(void* ring, void* ari, void* matrices, const void* sceneAtom, void* passData);
    static void hookRenderInteractPrompt(void* designerView);
    static void hookSetRenderLights(void* atom, void* re, const void* sunsList, const void* lightsList, float ambientLight);
};
DetourHooks::InitGlFn DetourHooks::origInitGl = nullptr;
DetourHooks::GetLightsFn DetourHooks::origGetLights = nullptr;
DetourHooks::InteriorAmbFn DetourHooks::origInteriorAmb = nullptr;
DetourHooks::RenderAudioFn DetourHooks::origRenderAudio = nullptr;
DetourHooks::CreateDevFn DetourHooks::origCreateDev = nullptr;
DetourHooks::CreateDevFn DetourHooks::origBdCreateDev = nullptr;
DetourHooks::RenderScShaderFn DetourHooks::origRenderScShader = nullptr;
DetourHooks::AtomRenderScFn DetourHooks::origAtomRenderSc = nullptr;
DetourHooks::EndSunShadowFn DetourHooks::origEndSunShadow = nullptr;
DetourHooks::EndLightShadowFn DetourHooks::origEndLightShadow = nullptr;
DetourHooks::WorldShadowDepthFn DetourHooks::origGlobeShadowDepth = nullptr;
DetourHooks::WorldShadowDepthFn DetourHooks::origRingShadowDepth = nullptr;
DetourHooks::RenderInteractPromptFn DetourHooks::origRenderInteractPrompt = nullptr;
DetourHooks::SetRenderLightsFn DetourHooks::origSetRenderLights = nullptr;

// Thread-local active render pass, projection, and frame context captured by DaAtom::RenderSc (PASS_Near == 3).
constexpr int kRenderPassNear = 3;
thread_local int g_renderPass = 0;
thread_local int g_atomRenderDepth = 0;
thread_local int g_nearRenderDepth = 0;
thread_local double g_renderProjection[16] = {};
thread_local bool g_hasRenderProjection = false;
thread_local void* g_renderMatrices = nullptr;
thread_local const void* g_renderSceneAtom = nullptr;
#endif

class ModsHook : public QObject
{
public:
    ModsHook() : m_dir(modsDir())
    {
        // No folder: do nothing at all, and write nothing anywhere.
        if (m_dir.isEmpty() || !QDir().mkpath(m_dir))
            return;
        // Qt makes the plugin while the client's application object is still being built. The client is set up, and
        // every plugin is loaded, when the event loop runs this.
        QTimer::singleShot(0, this, [this] { start(); });
    }

    ~ModsHook() override
    {
#ifdef DRYDOCK_LOOK
        RenderLastHook::look = nullptr;
#else
        m_inGameSettings.uninstall();
        ModsRenderLast::owner = nullptr;
        ModsBuildingRenderLast::owner = nullptr;
        if (m_loader) {
            m_loader->serverActors()->removeSuppressionDetours();
            m_loader->playerInput()->clearBinding();
            m_loader->playerInput()->setHooks(nullptr, {});
            m_loader->actors()->setSpeciesDnaLookup({});
            m_loader->buildings()->removeRenderHook();
            m_loader->viewscreen()->removeDetours();
            m_loader->actors()->setFrameContext(nullptr, nullptr);
            m_loader->worldNav()->setFrameContext(nullptr, nullptr);
        }
        for (void* target : m_installedDetours)
            os::detourRemove(target);
        m_installedDetours.clear();
#endif
        QString why;
        if (m_changed)
            swapSlot(m_table, m_slot, m_ours, m_theirs, &why);
    }

#ifndef DRYDOCK_LOOK
    void shipDrawn(void* ship, const double* projection, void* matrices, const void* sceneAtom)
    {
        if (!m_loader || !ship || !projection || !matrices || os::currentThreadId() != m_thread)
            return;
        m_loader->tick(); // first: a ship that was out of sight for a while gets a new handle here
        const bool inViewscreen = m_loader->viewscreen()->inRenderPass();
        if (!inViewscreen && g_atomRenderDepth == 0 && isFinite16(projection)) {
            std::memcpy(m_lastProjection, projection, sizeof m_lastProjection);
            m_hasProjection = true;
        }
        const quint8 aboardByte = readAt<quint8>(ship, m_binding.at().scIsAboard);
        if (aboardByte > 1)
            return;
        const bool aboard = aboardByte == 1;
        // Do not call drawn for a cloaked ship seen from outside (davessel.h:1727-1735, dasc.cpp:9614).
        if (!aboard && m_cloakLook) {
            float amount = 0, mode = 0;
            if (m_cloakLook(ship, &amount, &mode) && mode < 1.5f && amount >= 0.5f)
                return;
        }
        const double* model = m_matrix(matrices, static_cast<const char*>(ship) + m_binding.at().atomId);
        if (!model || model == m_identity() || !isPlace(model) || !isFinite16(projection))
            return;
        double vp[16] = {};
        float eye[3] = {};
        bool hasVp = false;
        if (!inViewscreen) {
            if (const OsmShip h = m_loader->ships() ? m_loader->ships()->handle(static_cast<const DaSc*>(ship)) : 0) {
                m_loader->audio()->setFrameMatrix(OSM_FRAME_SHIP, h, model);
                if (aboard && placeFor(sceneAtom).frameAtom == ship) {
                    mulColMajor4(projection, model, vp);
                    eyeFromModelCol(model, eye);
                    hasVp = true;
                    m_loader->npcHud()->setCameraFrame(vp, eye, QStringLiteral("%1:%2").arg(OSM_FRAME_SHIP).arg(h));
                    m_loader->playerInput()->setCameraFrame(OSM_FRAME_SHIP, h, model);
                }
            }
        }
        struct FrameContextGuard
        {
            mods::Loader* loader;
            void* prevMatrices;
            const void* prevSceneAtom;
            ~FrameContextGuard()
            {
                loader->actors()->setFrameContext(prevMatrices, prevSceneAtom);
                loader->worldNav()->setFrameContext(prevMatrices, prevSceneAtom);
            }
        } ctxGuard{m_loader, g_renderMatrices, g_renderSceneAtom};
        m_loader->actors()->setFrameContext(matrices, sceneAtom);
        m_loader->worldNav()->setFrameContext(matrices, sceneAtom);
        double pmv[16];
        mulColMajorToRowMajor(projection, model, pmv);
        ship::setPlayer(static_cast<const DaPerson*>(sceneAtom));
        const OsmShip h = m_loader->ships() ? m_loader->ships()->handle(static_cast<const DaSc*>(ship)) : 0;
        const uint32_t pEmp = (sceneAtom && m_empireId) ? m_empireId(sceneAtom) : 0u;
        // Before the mods are asked to draw: a mod that sees a ship without rooms takes it for one that has none.
        // Only walk/roster-refresh the ship the player is aboard so visible distant ships/stations incur zero lock or parse work.
        if (h) {
            if (aboard)
                m_loader->worldNav()->refreshShipLive(h, ship, true, pEmp, m_loader->nowSec());
            else
                m_loader->worldNav()->clearShipAboard(h);
        }
        m_loader->drawn(static_cast<const DaSc*>(ship), pmv);
        if (h && hasVp)
            m_loader->serverActors()->refreshLive(ship, OSM_FRAME_SHIP, h, sceneAtom, {pEmp, h, 0u}, m_loader->nowSec(), vp, eye);
    }

    void onGetLights(const void* ship, const double* model, void* lights)
    {
        if (!m_loader || !m_appendGlLight || !ship || !model || !lights)
            return;
        const OsmShip h = m_loader->shipHandle(static_cast<const DaSc*>(ship));
        if (!h)
            return;
        const quint8 aboardByte = readAt<quint8>(ship, m_binding.at().scIsAboard);
        if (aboardByte > 1)
            return;
        const bool aboard = aboardByte == 1;
        if (!aboard && m_cloakLook) {
            float amount = 0, mode = 0;
            if (m_cloakLook(ship, &amount, &mode) && mode < 1.5f && amount >= 0.5f)
                return;
        }
        if (!isPlace(model))
            return;
        // Camera eye in ship frame from column-major rigid model matrix: -R^T * t.
        const float eyeShip[3] = {
            float(-(model[0] * model[12] + model[1] * model[13] + model[2] * model[14])),
            float(-(model[4] * model[12] + model[5] * model[13] + model[6] * model[14])),
            float(-(model[8] * model[12] + model[9] * model[13] + model[10] * model[14])),
        };
        draw::CollectedLight buf[draw::Lights::kMaxLightsPerShip];
        const uint32_t count = m_loader->lights()->collectForShip(h, eyeShip, aboard, buf, draw::Lights::kMaxLightsPerShip);
        if (count == 0)
            return;
        const quint32 atomId = readAt<quint32>(ship, m_binding.at().atomId);
        for (uint32_t i = 0; i < count; ++i) {
            const draw::CollectedLight& c = buf[i];
            GameAuGLLight g = {};
            g.atomId = atomId;
            g.enabled = 1;
            g.kL = c.kL;
            g.kQ = c.kQ;
            g.r = c.rgb[0];
            g.g = c.rgb[1];
            g.b = c.rgb[2];
            g.a = 1.f;
            g.pos[0] = model[0] * c.at[0] + model[4] * c.at[1] + model[8] * c.at[2] + model[12];
            g.pos[1] = model[1] * c.at[0] + model[5] * c.at[1] + model[9] * c.at[2] + model[13];
            g.pos[2] = model[2] * c.at[0] + model[6] * c.at[1] + model[10] * c.at[2] + model[14];
            g.cosOuter = c.cosOuter <= -1.f ? -2.f : c.cosOuter;
            g.cosInner = c.cosInner <= -1.f ? -2.f : c.cosInner;
            g.dir[0] = model[0] * c.dir[0] + model[4] * c.dir[1] + model[8] * c.dir[2];
            g.dir[1] = model[1] * c.dir[0] + model[5] * c.dir[1] + model[9] * c.dir[2];
            g.dir[2] = model[2] * c.dir[0] + model[6] * c.dir[1] + model[10] * c.dir[2];
            g.role = 9; // AuGLLight::Effect
            m_appendGlLight(lights, &g);
        }
    }

    void onInteriorAmbient(const void* ship, const QString* roomName, float* r, float* g, float* b)
    {
        if (!m_loader || !ship || !r || !g || !b)
            return;
        const OsmShip h = m_loader->shipHandle(static_cast<const DaSc*>(ship));
        if (!h)
            return;
        const auto mult = m_loader->lights()->roomMultiplier(h, roomName ? *roomName : QString(), m_loader->nowSec());
        *r = std::clamp(*r * mult[0], 0.f, 1.f);
        *g = std::clamp(*g * mult[1], 0.f, 1.f);
        *b = std::clamp(*b * mult[2], 0.f, 1.f);
    }

    void onRenderAudio(void* ship)
    {
        if (!m_loader || !ship || !m_binding.at().scSiren || !m_binding.at().scAudioSiren)
            return;
        const OsmShip h = m_loader->shipHandle(static_cast<const DaSc*>(ship));
        if (!h)
            return;
        const uint32_t mask = m_loader->audio()->mutedAlertMask(h, m_loader->nowSec());
        if (!mask)
            return;
        int* sirenPtr = reinterpret_cast<int*>(static_cast<char*>(ship) + m_binding.at().scSiren);
        const auto bitFor = [](int s) -> uint32_t {
            if (s == 3) return OSM_ALERT_RED;
            if (s == 2) return OSM_ALERT_YELLOW;
            if (s == 1) return OSM_ALERT_GREEN;
            return 0u;
        };
        const uint32_t sirenBit = bitFor(*sirenPtr);
        if (sirenBit & mask)
            *sirenPtr = 0;

        bool stopPlaying = (sirenBit & mask) != 0;
        if (!stopPlaying && m_loader->ships()) {
            OsmShipState st = {};
            if (m_loader->ships()->state(h, &st) && (st.has & OSM_HAS_ALERT)) {
                const uint32_t alertBit = st.alert == OSM_RED ? uint32_t(OSM_ALERT_RED) : (st.alert == OSM_YELLOW ? uint32_t(OSM_ALERT_YELLOW) : (st.alert == OSM_GREEN ? uint32_t(OSM_ALERT_GREEN) : 0u));
                stopPlaying = (alertBit & mask) != 0;
            }
        }
        if (stopPlaying)
            m_loader->audio()->stopRawAlSource(readAt<uint32_t>(ship, m_binding.at().scAudioSiren));
    }

    void onCreateDeviceObjects(void* ship, void* ari)
    {
        const OsmShip h = (m_loader && ship) ? m_loader->shipHandle(static_cast<const DaSc*>(ship)) : 0;
        const int vaosOff = m_binding.at().scVaosCreated;
        if (h && vaosOff && m_deleteDeviceObjects && m_loader->parts()->takeRebuildNeeded(h, m_loader->nowSec()) &&
            readAt<quint8>(ship, vaosOff) != 0) {
            m_deleteDeviceObjects(ship, ari);
        }
        const int bitsOff = m_binding.at().partBits;
        if (h && vaosOff && bitsOff && m_lockDesign && m_unlockDesign && m_designParts &&
            readAt<quint8>(ship, vaosOff) == 0 && m_loader->parts()->hasHidden(h)) {
            struct RestoreBits
            {
                std::vector<quint8*> patched;
                ~RestoreBits()
                {
                    for (quint8* p : patched)
                        *p &= quint8(~0x04u);
                }
            } guard;
            const void* design = m_lockDesign(ship);
            if (design) {
                const auto* parts = static_cast<const QHash<quint16, void*>*>(m_designParts(design));
                if (parts && parts->size() >= 0 && parts->size() <= 0x10000) {
                    for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
                        if (!it.value() || !m_loader->parts()->isHidden(h, it.key()))
                            continue;
                        quint8* bits = reinterpret_cast<quint8*>(static_cast<char*>(it.value()) + bitsOff);
                        if (!(*bits & 0x04u)) {
                            *bits |= 0x04u;
                            guard.patched.push_back(bits);
                        }
                    }
                }
            }
            m_unlockDesign(ship);
            DetourHooks::origCreateDev(ship, ari);
            return;
        }
        DetourHooks::origCreateDev(ship, ari);
    }

    void onBdCreateDeviceObjects(void* bd, void* ari)
    {
        const int bitsOff = m_binding.at().partBits;
        if (m_loader && bd && bitsOff && m_bdLockDesign && m_bdUnlockDesign && m_bdDesignParts) {
            const OsmBuilding h = m_loader->buildings()->handleFor(bd);
            if (h && !m_loader->buildings()->hasCachedParts(h))
                m_loader->buildings()->readBuildingParts(bd, m_binding, nullptr, nullptr);
            if (h && m_loader->buildings()->hasRuntimeHidden(h)) {
                struct RestoreBits
                {
                    std::vector<quint8*> patched;
                    ~RestoreBits()
                    {
                        for (quint8* p : patched)
                            *p &= quint8(~0x04u);
                    }
                } guard;
                const void* design = m_bdLockDesign(bd);
                if (design) {
                    const auto* parts = static_cast<const QHash<quint16, void*>*>(m_bdDesignParts(design));
                    if (parts && parts->size() >= 0 && parts->size() <= 0x10000) {
                        for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
                            if (!it.value() || !m_loader->buildings()->isRuntimeHidden(h, uint32_t(it.key())))
                                continue;
                            quint8* bits = reinterpret_cast<quint8*>(static_cast<char*>(it.value()) + bitsOff);
                            if (!(*bits & 0x04u)) {
                                *bits |= 0x04u;
                                guard.patched.push_back(bits);
                            }
                        }
                    }
                }
                m_bdUnlockDesign(bd);
                DetourHooks::origBdCreateDev(bd, ari);
                return;
            }
        }
        DetourHooks::origBdCreateDev(bd, ari);
    }

    void onRenderScShader(void* ship, const double* model)
    {
        if (!m_loader || !ship || !model || os::currentThreadId() != m_thread)
            return;
        // Inside DaAtom::RenderSc (including nested views), never fall back to a stale RenderLast projection.
        const double* proj = (g_hasRenderProjection && isFinite16(g_renderProjection))
                                 ? g_renderProjection
                                 : ((g_atomRenderDepth == 0 && m_hasProjection && isFinite16(m_lastProjection))
                                        ? m_lastProjection
                                        : nullptr);
        if (!proj)
            return;
        const OsmShip h = m_loader->shipHandle(static_cast<const DaSc*>(ship));
        if (!h || !isPlace(model))
            return;
        const quint8 aboardByte = readAt<quint8>(ship, m_binding.at().scIsAboard);
        const bool aboard = aboardByte == 1;
        if (g_renderPass == kRenderPassNear && aboardByte <= 1 && !m_loader->viewscreen()->inRenderPass()) {
            m_loader->audio()->setFrameMatrix(OSM_FRAME_SHIP, h, model);
            if (aboard && placeFor(g_renderSceneAtom).frameAtom == ship) {
                double vp[16];
                float eye[3];
                mulColMajor4(proj, model, vp);
                eyeFromModelCol(model, eye);
                m_loader->npcHud()->setCameraFrame(vp, eye, QStringLiteral("%1:%2").arg(OSM_FRAME_SHIP).arg(h));
                m_loader->playerInput()->setCameraFrame(OSM_FRAME_SHIP, h, model);
            }
        }
        const bool drawParts = m_loader->parts()->hasQueuedDraws(h);
        const bool drawActors = g_renderPass == kRenderPassNear;
        draw::CollectedLight buf[draw::Lights::kMaxLightsPerShip];
        uint32_t lightCount = 0u;
        if (drawParts || drawActors) {
            float eyeShip[3];
            eyeFromModelCol(model, eyeShip);
            lightCount = m_loader->lights()->collectForShip(h, eyeShip, aboard, buf, draw::Lights::kMaxLightsPerShip);
        }
        if (drawParts) {
            double pmv[16];
            mulColMajorToRowMajor(proj, model, pmv);
            float ambient[3] = {0.35f, 0.35f, 0.35f};
            if (const int ambOff = m_binding.at().scAmbientRgb) {
                std::memcpy(ambient, static_cast<const char*>(ship) + ambOff, sizeof ambient);
                const auto mult = m_loader->lights()->roomMultiplier(h, QString(), m_loader->nowSec());
                ambient[0] = std::clamp(ambient[0] * mult[0], 0.f, 1.f);
                ambient[1] = std::clamp(ambient[1] * mult[1], 0.f, 1.f);
                ambient[2] = std::clamp(ambient[2] * mult[2], 0.f, 1.f);
            }
            uint32_t surfaceTex[15] = {};
            const uint32_t surfaceTexCount = m_binding.at().scSurfaceTex ? 15u : 0u;
            if (surfaceTexCount)
                std::memcpy(surfaceTex, static_cast<const char*>(ship) + m_binding.at().scSurfaceTex, sizeof(surfaceTex));
            m_loader->parts()->renderQueued(h, pmv, ambient, buf, lightCount, surfaceTexCount ? surfaceTex : nullptr, surfaceTexCount);
        }
        if (drawActors)
            m_loader->actors()->renderShip(h, ship, model, proj, buf, lightCount);
    }

    void beginAtomRenderSc(const void* atom, int pass, const double* projection, void* matrices, const void* sceneAtom, bool isOuterNear)
    {
        if (!m_loader || os::currentThreadId() != m_thread)
            return;
        if (isOuterNear && !m_loader->viewscreen()->inRenderPass()) {
            if (atom)
                m_lastSolarSystemAtom = atom;
            takePlace(sceneAtom);
        }
        m_loader->actors()->setFramePass(pass, projection);
        m_loader->actors()->setFrameContext(matrices, sceneAtom);
        m_loader->worldNav()->setFrameContext(matrices, sceneAtom);
    }

    void endAtomRenderSc(int prevPass, const double* prevProjection, void* prevMatrices, const void* prevSceneAtom)
    {
        if (!m_loader || os::currentThreadId() != m_thread)
            return;
        m_loader->actors()->setFrameContext(prevMatrices, prevSceneAtom);
        m_loader->worldNav()->setFrameContext(prevMatrices, prevSceneAtom);
        m_loader->actors()->setFramePass(prevPass, prevProjection);
    }

    void onAtomRenderScAfter(const double* projection, void* matrices, const void* sceneAtom, int pass)
    {
        if (!m_loader || pass != kRenderPassNear || os::currentThreadId() != m_thread)
            return;
        if (m_loader->viewscreen()->inRenderPass())
            return;
        const double* validProj = (projection && isFinite16(projection))
                                      ? projection
                                      : (g_hasRenderProjection && isFinite16(g_renderProjection) ? g_renderProjection : nullptr);
        if (!validProj)
            return;
        const double now = m_loader->nowSec();
        const uint32_t pEmp = (sceneAtom && m_empireId) ? m_empireId(sceneAtom) : 0u;
        if (sceneAtom && m_sentientIsAlert)
            m_lastInCombat = m_sentientIsAlert(sceneAtom);
        // `atom` is the solar system, never a world, so the world is the one that the player is on.
        const ScenePlace& place = placeFor(sceneAtom);
        const void* const world = place.world;
        const double* worldModel = nullptr;
        if (world && matrices && m_matrix && m_identity && m_binding.at().atomId > 0) {
            worldModel = m_matrix(matrices, static_cast<const char*>(world) + m_binding.at().atomId);
            if (worldModel && (worldModel == m_identity() || !isPlace(worldModel)))
                worldModel = nullptr;
        }
        m_loader->worldNav()->refreshWorldLive(world, sceneAtom, now);
        {
            float ambRgb[3] = {}, fogRgb[3] = {};
            float fogDensity = 0.f, sunlight = 1.f;
            bool hasSceneAmb = false;
            m_loader->worldNav()->worldAtmosphere(ambRgb, fogRgb, &fogDensity, &sunlight, &hasSceneAmb);
            m_loader->actors()->setWorldAtmosphere(sunlight, ambRgb, fogRgb, fogDensity, hasSceneAmb);
        }
        m_loader->audio()->setFrameMatrix(OSM_FRAME_WORLD, 0u, worldModel);
        if (world) {
            if (worldModel && place.frameKind == OSM_FRAME_WORLD) {
                double vp[16];
                float eye[3];
                mulColMajor4(validProj, worldModel, vp);
                eyeFromModelCol(worldModel, eye);
                m_loader->npcHud()->setCameraFrame(vp, eye, QStringLiteral("%1:0").arg(OSM_FRAME_WORLD));
                m_loader->playerInput()->setCameraFrame(OSM_FRAME_WORLD, 0u, worldModel);
                m_loader->serverActors()->refreshLive(world, OSM_FRAME_WORLD, 0u, sceneAtom, {pEmp, 0u, 0u}, now, vp, eye);
            }
            m_loader->worldNav()->onWorldFrame(world, validProj);
        } else {
            m_loader->worldNav()->onWorldProjection(validProj);
        }
        if (m_lastWorldTickSec < 0.0 || now < m_lastWorldTickSec || now - m_lastWorldTickSec >= 0.002) {
            m_lastWorldTickSec = now;
            m_loader->worldTick(now);
        }
        if (world && worldModel)
            m_loader->actors()->renderWorld(world, validProj);
        logRoute(now);
    }

    void onEndSunShadow(const void* cascadesA, const void* cascadesB)
    {
        if (m_loader)
            m_loader->actors()->captureSunShadows(cascadesA, cascadesB);
    }

    void onEndLightShadow(const void* lightShadows)
    {
        if (m_loader)
            m_loader->actors()->captureLightShadows(lightShadows);
    }

    void onWorldShadowDepth(void* worldAtom, const void* passData, const void* matrices)
    {
        if (m_loader)
            m_loader->actors()->renderShadowDepth(worldAtom, passData, matrices);
    }

    void onSetRenderLights(const void* atom, const void* sunsList, const void* lightsList, float ambientLight)
    {
        if (!m_loader || os::currentThreadId() != m_thread || m_loader->viewscreen()->inRenderPass())
            return;
        // Skip non-world DaAtom::SetRenderLights calls (DaDesignBase / DaArena) once a solar system atom is known.
        if (m_lastSolarSystemAtom && atom && atom != m_lastSolarSystemAtom)
            return;
        draw::Actors::SceneLights sl;
        game::extractSceneLights(sunsList, lightsList, ambientLight, &sl);
        m_loader->actors()->setSceneLights(sl);
    }

    void onRenderInteractPrompt(void* designerView)
    {
        if (!m_loader)
            return;
        const bool inCombat = (g_renderSceneAtom && m_sentientIsAlert) ? m_sentientIsAlert(g_renderSceneAtom) : m_lastInCombat;
        m_loader->playerInput()->setAutoDismissState(inCombat, isModalUiOpen());
        m_loader->playerInput()->onRenderInteractPrompt(designerView);
        bool showHud = true;
        if (designerView && m_binding.at().designerRenderInfo && m_binding.at().ariShowHud) {
            const void* ari = readAt<const void*>(designerView, m_binding.at().designerRenderInfo);
            showHud = ari && readAt<quint8>(ari, m_binding.at().ariShowHud) != 0;
        }
        m_loader->npcHud()->renderOverlay(designerView, showHud);
    }

#endif

private:
    void log(const QString& line) const
    {
        QMutexLocker locked(&m_logLock);
        QFile f(QDir(m_dir).filePath(QStringLiteral("mods.log")));
        if (f.open(QIODevice::Append | QIODevice::Text))
            f.write((QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + QLatin1Char(' ') + line + QLatin1Char('\n')).toUtf8());
    }

    void start()
    {
#ifdef DRYDOCK_LOOK
        const QString me = QStringLiteral("Drydock mods, test displays (process %1): ").arg(QCoreApplication::applicationPid());
#else
        const QString me = QStringLiteral("Drydock mods (process %1): ").arg(QCoreApplication::applicationPid());
#endif
        QString coexistWhy;
        if (shouldStayIdleForOtherHooks(qEnvironmentVariable("QT_QPA_GENERIC_PLUGINS"),
                                        qEnvironmentVariable("LD_PRELOAD"),
                                        loadedLibraryBasenames(),
                                        &coexistWhy,
                                        qEnvironmentVariable("OPENSHORES_HOOKS"))) {
            log(me + QStringLiteral("idle, because %1").arg(coexistWhy));
            return;
        }
        QString why;
        if (!m_binding.bindRunning(&why)) {
            log(me + QStringLiteral("off, nothing is changed: %1").arg(why));
            return;
        }
        m_table = m_binding.table(game::kScTable);
        m_slot = m_binding.slotOf(game::kScTable, game::kRenderLast);
        m_theirs = m_binding.fn(game::kRenderLast);
#ifdef DRYDOCK_LOOK
        m_ours = reinterpret_cast<quintptr>(&RenderLastHook::call);

        m_clock.start();
        m_look = std::make_unique<TestLook>(
            gameCalls(m_binding),
            [this](const double ship[16], const QVector<TestFace>& faces, TestLook::Drawn* drawn, QString* reason) {
                TestPainter::Did did;
                const bool good = m_painter.paint(ship, faces, RenderLastHook::first, &did, reason);
                drawn->setUp = did.setUp;
                drawn->foreign = did.foreign;
                return good;
            },
            [this](const QString& line) { log(line); }, [this] { return m_clock.nsecsElapsed(); });
        m_look->whenOff = [this] {
            QString reason;
            m_changed = !swapSlot(m_table, m_slot, m_ours, m_theirs, &reason);
            log(m_changed ? QStringLiteral("DaSc::RenderLast isn't back in its table (%1); the hook only passes it on").arg(reason)
                          : QStringLiteral("DaSc::RenderLast is back in its table"));
        };
        RenderLastHook::game = reinterpret_cast<RenderLastHook::Function>(m_theirs);
        RenderLastHook::look = m_look.get();
        RenderLastHook::first = qEnvironmentVariable("DRYDOCK_MODS_DRAW") == QLatin1String("first");
        if (m_table != 0 && m_slot >= 0 && m_theirs != 0)
            m_changed = swapSlot(m_table, m_slot, m_theirs, m_ours, &why);
        if (!m_changed) {
            if (why.isEmpty())
                why = QStringLiteral("DaSc::RenderLast vtable entry is invalid");
            log(me + QStringLiteral("off, nothing is changed: %1").arg(why));
            return;
        }
        log(me + QStringLiteral("on, %1, drawing %2 the game's RenderLast%3")
                     .arg(QLatin1String(m_binding.build()->label),
                          RenderLastHook::first ? QStringLiteral("before") : QStringLiteral("after"),
                          why.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(why)));
#else
        m_thread = os::currentThreadId();
        m_matrix = reinterpret_cast<MatrixFn>(m_binding.fn(game::kMatrix));
        m_identity = reinterpret_cast<IdentityFn>(m_binding.fn(game::kIdentity));
        m_cloakLook = reinterpret_cast<CloakLookFn>(m_binding.fn(game::kCloakLook));
        m_lockDesign = reinterpret_cast<LockDesignFn>(m_binding.fn(game::kLockDesign));
        m_unlockDesign = reinterpret_cast<UnlockDesignFn>(m_binding.fn(game::kUnlockDesign));
        m_designParts = reinterpret_cast<DesignPartsFn>(m_binding.fn(game::kDesignParts));
        m_bdLockDesign = reinterpret_cast<LockDesignFn>(m_binding.fn(names::kBdLockDesign));
        m_bdUnlockDesign = reinterpret_cast<UnlockDesignFn>(m_binding.fn(names::kBdUnlockDesign));
        m_bdDesignParts = reinterpret_cast<DesignPartsFn>(m_binding.fn(names::kBdDesignParts));
        m_deleteDeviceObjects = reinterpret_cast<DeleteDevFn>(m_binding.fn(game::kDeleteDeviceObjects));
        m_appendGlLight = reinterpret_cast<AppendLightFn>(m_binding.fn(game::kAppendGlLight));
        m_atomLocation = reinterpret_cast<AtomLocFn>(m_binding.fn(names::kAtomLocation));
        m_sentientIsAlert = reinterpret_cast<SentientAlertFn>(m_binding.fn(names::kSentientIsAlert));
        m_empireId = reinterpret_cast<EmpireIdFn>(m_binding.fn(names::kEmpireId));
        m_types.bind(m_binding);
        m_ours = reinterpret_cast<quintptr>(&ModsRenderLast::call);

        // A5: Verify vtable/slot/target and install RenderLast swap BEFORE creating or starting loader/mixins.
        ModsRenderLast::game = reinterpret_cast<ModsRenderLast::Function>(m_theirs);
        ModsRenderLast::owner = this;
        ModsRenderLast::first = qEnvironmentVariable("DRYDOCK_MODS_DRAW") == QLatin1String("first");
        if (m_table != 0 && m_slot >= 0 && m_theirs != 0)
            m_changed = swapSlot(m_table, m_slot, m_theirs, m_ours, &why);
        if (!shouldStartLoader(m_table, m_slot, m_theirs, m_changed)) {
            ModsRenderLast::owner = nullptr;
            ModsRenderLast::game = nullptr;
            if (why.isEmpty())
                why = QStringLiteral("DaSc::RenderLast vtable entry is invalid");
            log(me + QStringLiteral("off, RenderLast not hooked (zero mods started): %1").arg(why));
            return;
        }

        // Intentionally never deleted: mixins may run through the loader until the process ends.
        m_loader = new mods::Loader(m_binding, QDir(m_dir), [this](const QString& line) { log(line); });
        m_loader->mixins()->claim(m_table + quintptr(m_slot) * sizeof(void*), sizeof(void*), QStringLiteral("hook"));
        m_loader->starmap()->bind(m_binding);
        m_loader->buildings()->bind(m_binding);
        m_loader->viewscreen()->bind(m_binding);
        m_loader->worldNav()->bind(m_binding);
        m_loader->serverActors()->bind(m_binding);
        m_loader->actors()->bind(m_binding);
        m_loader->actors()->setSpeciesDnaLookup([wn = m_loader->worldNav()](const QString& speciesName, QByteArray* out) {
            return wn && wn->lookupSpeciesDna(speciesName, out);
        });
        m_loader->playerInput()->bind(m_binding);
        m_loader->start(resolveModsRoot(QDir(m_dir)));
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, [this] {
            m_inGameSettings.uninstall();
            if (m_loader) {
                m_loader->stop();
                m_loader->serverActors()->removeSuppressionDetours();
            }
        });

        // Install optional API 1.2 InGameSettings "Mods" tab injector.
        m_inGameSettings.install(
            QDir(m_dir),
            [this] { return m_loader ? m_loader->modEntries() : QVector<ui::ModEntry>{}; },
            [this] { return m_loader ? m_loader->packEntries() : QVector<ui::PackEntry>{}; },
            [this] {
                if (m_loader)
                    m_loader->reloadSettings();
            },
            [this](const QString& line) { log(line); });

        // Install optional API 1.1 live engine detours. Failure on any one only disables that feature.
        QStringList hooked, skipped;
        const auto installOne = [this, &hooked, &skipped](const char* name, const char* sym, auto replacement, auto* trampoline) {
            void* target = reinterpret_cast<void*>(m_binding.fn(sym));
            if (!target) {
                skipped << QStringLiteral("%1 (missing)").arg(QLatin1String(name));
                return;
            }
            void* tramp = nullptr;
            if (os::detourInstall(target, reinterpret_cast<void*>(replacement), &tramp) && tramp) {
                *trampoline = reinterpret_cast<std::decay_t<decltype(*trampoline)>>(tramp);
                m_installedDetours.push_back(target);
                hooked << QLatin1String(name);
            } else {
                skipped << QStringLiteral("%1 (detour failed)").arg(QLatin1String(name));
            }
        };
        installOne("InitializeGL", game::kInitializeGL, &DetourHooks::hookInitGl, &DetourHooks::origInitGl);
        installOne("GetRenderLightsRecursive", game::kGetRenderLightsRecursive, &DetourHooks::hookGetLights, &DetourHooks::origGetLights);
        installOne("InteriorAmbientLight", game::kInteriorAmbientLight, &DetourHooks::hookInteriorAmb, &DetourHooks::origInteriorAmb);
        installOne("RenderAudioSources", game::kRenderAudioSources, &DetourHooks::hookRenderAudio, &DetourHooks::origRenderAudio);
        installOne("CreateDeviceObjects", game::kCreateDeviceObjects, &DetourHooks::hookCreateDev, &DetourHooks::origCreateDev);
        installOne("DaBd::CreateDeviceObjects", names::kBdCreateDeviceObjects, &DetourHooks::hookBdCreateDev, &DetourHooks::origBdCreateDev);
        installOne("RenderScShader", game::kRenderScShader, &DetourHooks::hookRenderScShader, &DetourHooks::origRenderScShader);

        // Install optional API 1.3 dispatch detours (safely gated on verified symbol presence).
        installOne("DaAtom::RenderSc", names::kAtomRenderSc, &DetourHooks::hookAtomRenderSc, &DetourHooks::origAtomRenderSc);
        installOne("AuGLSL::EndSunShadowMap", names::kEndSunShadowMap, &DetourHooks::hookEndSunShadow, &DetourHooks::origEndSunShadow);
        installOne("AuGLSL::EndLightShadowMaps", names::kEndLightShadowMaps, &DetourHooks::hookEndLightShadow, &DetourHooks::origEndLightShadow);
        installOne("DaWorldGlobe::RenderSunShadowDepth", names::kGlobeRenderSunShadowDepth, &DetourHooks::hookGlobeShadowDepth, &DetourHooks::origGlobeShadowDepth);
        installOne("DaWorldRingSection::RenderSunShadowDepth", names::kRingRenderSunShadowDepth, &DetourHooks::hookRingShadowDepth, &DetourHooks::origRingShadowDepth);
        installOne("AuDesignerView::RenderInteractPrompt", names::kRenderInteractPrompt, &DetourHooks::hookRenderInteractPrompt, &DetourHooks::origRenderInteractPrompt);
        installOne("DaAtom::SetRenderLights", names::kSetRenderLights, &DetourHooks::hookSetRenderLights, &DetourHooks::origSetRenderLights);
        if (m_loader->serverActors()->installSuppressionDetours(m_binding))
            hooked << QStringLiteral("ServerActors suppression");
        else
            skipped << QStringLiteral("ServerActors suppression (unavailable)");

        // Install optional API 1.2 Buildings RenderLast hook and Viewscreen detours.
        void* bdOrig = nullptr;
        ModsBuildingRenderLast::owner = this;
        if (m_loader->buildings()->installRenderHook(reinterpret_cast<void*>(&ModsBuildingRenderLast::call), &bdOrig) && bdOrig) {
            ModsBuildingRenderLast::game = reinterpret_cast<ModsBuildingRenderLast::Function>(bdOrig);
            hooked << QStringLiteral("DaBd::RenderLast");
        } else {
            ModsBuildingRenderLast::owner = nullptr;
            skipped << QStringLiteral("DaBd::RenderLast (unavailable)");
        }
        m_loader->viewscreen()->installDetours(&hooked, &skipped);

        log(me + QStringLiteral("on, %1, drawing %2 the game's RenderLast%3%4%5")
                     .arg(QLatin1String(m_binding.build()->label),
                          ModsRenderLast::first ? QStringLiteral("before") : QStringLiteral("after"),
                          why.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(why),
                          hooked.isEmpty() ? QString() : QStringLiteral("; FX hooks: %1").arg(hooked.join(QStringLiteral(", "))),
                          skipped.isEmpty() ? QString() : QStringLiteral("; skipped: %1").arg(skipped.join(QStringLiteral(", ")))));
#endif
    }

    QString m_dir;
    mutable QMutex m_logLock;
    Binding m_binding;
    quintptr m_table = 0, m_theirs = 0, m_ours = 0; // the one entry that is changed: where, and what was and is in it
    int m_slot = -1;
    bool m_changed = false;
#ifdef DRYDOCK_LOOK
    QElapsedTimer m_clock;
    TestPainter m_painter;
    std::unique_ptr<TestLook> m_look;
#else
    using MatrixFn = const double* (*)(const void*, const void*);
    using IdentityFn = const double* (*)();
    using CloakLookFn = bool (*)(const void*, float*, float*);
    using LockDesignFn = const void* (*)(const void*);
    using UnlockDesignFn = void (*)(const void*);
    using DesignPartsFn = const void* (*)(const void*);
    using DeleteDevFn = void (*)(void*, void*);
    using AppendLightFn = void (*)(void*, const void*);
    using AtomLocFn = void (*)(void*, const void*);
    using SentientAlertFn = bool (*)(const void*);
    using EmpireIdFn = uint32_t (*)(const void*);
    using ScenePlace = game::ScenePlace;

    // The player's place, taken once a frame at the start of the near pass; RenderLast comes after it in the same frame.
    const ScenePlace& placeFor(const void* sceneAtom)
    {
        if (sceneAtom != m_placeOf) {
            m_place = game::placeOf(m_types, sceneAtom);
            m_placeOf = sceneAtom;
        }
        return m_place;
    }

    void takePlace(const void* sceneAtom)
    {
        m_placeOf = nullptr;
        m_place = {};
        const ScenePlace& place = placeFor(sceneAtom);
        uint32_t handle = 0;
        if (place.frameKind == OSM_FRAME_SHIP)
            handle = m_loader->ships() ? m_loader->ships()->handle(static_cast<const DaSc*>(place.frameAtom)) : 0;
        else if (place.frameKind == OSM_FRAME_BUILDING)
            handle = m_loader->buildings()->handleFor(place.frameAtom);
        const bool known = place.hasPose && (handle || place.frameKind == OSM_FRAME_WORLD);
        m_loader->playerInput()->setPlace(known ? place.frameKind : 0u, handle, known ? place.pose : nullptr);
    }

    // What came of the way from the game to a drawn NPC, for mods.log: one line when it changes, not more.
    void logRoute(double now)
    {
        if (now >= m_nextRouteLook || now < m_nextRouteLook - 10.0) {
            m_nextRouteLook = now + 0.5;
            const quint32 worldId = m_place.world ? readAt<quint32>(m_place.world, m_binding.at().atomId) : 0u;
            const OsmShip ship = m_place.frameKind == OSM_FRAME_SHIP && m_loader->ships()
                                     ? m_loader->ships()->findHandle(static_cast<const DaSc*>(m_place.frameAtom)) : 0;
            for (const QString& line : m_routeLog.look(*m_loader, worldId, ship, now))
                log(line);
        }
    }

    uint32_t m_thread = 0;
    MatrixFn m_matrix = nullptr;
    IdentityFn m_identity = nullptr;
    CloakLookFn m_cloakLook = nullptr;
    LockDesignFn m_lockDesign = nullptr;
    UnlockDesignFn m_unlockDesign = nullptr;
    DesignPartsFn m_designParts = nullptr;
    LockDesignFn m_bdLockDesign = nullptr;
    UnlockDesignFn m_bdUnlockDesign = nullptr;
    DesignPartsFn m_bdDesignParts = nullptr;
    DeleteDevFn m_deleteDeviceObjects = nullptr;
    AppendLightFn m_appendGlLight = nullptr;
    AtomLocFn m_atomLocation = nullptr;
    SentientAlertFn m_sentientIsAlert = nullptr;
    EmpireIdFn m_empireId = nullptr;
    game::AtomTypes m_types;
    ScenePlace m_place;
    const void* m_placeOf = nullptr;
    mods::RouteLog m_routeLog;
    double m_nextRouteLook = 0.0;
    std::vector<void*> m_installedDetours;
    double m_lastProjection[16] = {};
    bool m_hasProjection = false;
    const void* m_lastSolarSystemAtom = nullptr;
    bool m_lastInCombat = false;
    double m_lastWorldTickSec = -1.0;
    mods::Loader* m_loader = nullptr;
    ui::InGameSettings m_inGameSettings;
public:
    void buildingDrawn(void* bd, const double* projection, void* matrices, const void* sceneAtom)
    {
        if (!m_loader || !bd || !projection || !matrices || !m_matrix || !m_identity || os::currentThreadId() != m_thread)
            return;
        const int atomOff = m_binding.at().atomId;
        if (atomOff <= 0)
            return;
        const double* model = m_matrix(matrices, static_cast<const char*>(bd) + atomOff);
        if (!model || model == m_identity() || !isPlace(model) || !isFinite16(projection))
            return;
        double pmv[16];
        mulColMajorToRowMajor(projection, model, pmv);
        const quint32 bdAtomId = readAt<quint32>(bd, atomOff);
        const bool aboard = placeFor(sceneAtom).frameAtom == bd;
        const OsmBuilding bdHandle = m_loader->buildings()->handleFor(bd);
        if (bdHandle) {
            m_loader->buildings()->setAboard(bdHandle, aboard);
            m_loader->actors()->setFrameAtom(OSM_FRAME_BUILDING, bdHandle, bdAtomId);
        }
        double vp[16] = {};
        float eye[3] = {};
        bool hasVp = false;
        if (!m_loader->viewscreen()->inRenderPass() && bdHandle) {
            m_loader->audio()->setFrameMatrix(OSM_FRAME_BUILDING, bdHandle, model);
            if (aboard) {
                mulColMajor4(projection, model, vp);
                eyeFromModelCol(model, eye);
                hasVp = true;
                m_loader->npcHud()->setCameraFrame(vp, eye, QStringLiteral("%1:%2").arg(OSM_FRAME_BUILDING).arg(bdHandle));
                m_loader->playerInput()->setCameraFrame(OSM_FRAME_BUILDING, bdHandle, model);
            }
        }
        struct FrameContextGuard
        {
            mods::Loader* loader;
            void* prevMatrices;
            const void* prevSceneAtom;
            ~FrameContextGuard()
            {
                loader->actors()->setFrameContext(prevMatrices, prevSceneAtom);
                loader->worldNav()->setFrameContext(prevMatrices, prevSceneAtom);
            }
        } ctxGuard{m_loader, g_renderMatrices, g_renderSceneAtom};
        m_loader->actors()->setFrameContext(matrices, sceneAtom);
        m_loader->worldNav()->setFrameContext(matrices, sceneAtom);
        uint32_t designId = 0;
        QVector<QByteArray> packedParts;
        if (!m_loader->buildings()->readBuildingParts(bd, m_binding, &designId, &packedParts))
            return;
        float origin[3] = {};
        const float* originPtr = nullptr;
        if (m_atomLocation) {
            ship::Point loc = {};
            m_atomLocation(&loc, bd);
            if (std::isfinite(loc.x) && std::isfinite(loc.y) && std::isfinite(loc.z)) {
                origin[0] = float(loc.x);
                origin[1] = float(loc.y);
                origin[2] = float(loc.z);
                originPtr = origin;
            }
        }
        const double now = m_loader->nowSec();
        m_loader->buildingDrawn(bd, originPtr, pmv, packedParts, now, designId);
        if (aboard && !m_loader->viewscreen()->inRenderPass() && bdHandle) {
            const uint32_t pEmp = (sceneAtom && m_empireId) ? m_empireId(sceneAtom) : 0u;
            m_loader->serverActors()->refreshLive(bd, OSM_FRAME_BUILDING, bdHandle, sceneAtom, {pEmp, 0u, bdHandle}, now,
                                                  hasVp ? vp : nullptr, hasVp ? eye : nullptr);
        }
    }
private:
#endif
};

#ifndef DRYDOCK_LOOK
void ModsRenderLast::call(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom,
                          void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6)
{
    if (first && owner)
        owner->shipDrawn(ship, projection, matrices, sceneAtom);
    if (game)
        game(ship, projection, info, matrices, sceneAtom, shadow1, shadow2, shadow3, shadow4, shadow5, shadow6);
    if (!first && owner)
        owner->shipDrawn(ship, projection, matrices, sceneAtom);
}

void ModsBuildingRenderLast::call(void* bd, const double* projection, void* info, void* matrices, const void* sceneAtom,
                                  void* shadow1, void* shadow2, void* shadow3, void* shadow4, void* shadow5, void* shadow6)
{
    if (game)
        game(bd, projection, info, matrices, sceneAtom, shadow1, shadow2, shadow3, shadow4, shadow5, shadow6);
    if (owner)
        owner->buildingDrawn(bd, projection, matrices, sceneAtom);
}

void DetourHooks::hookInitGl(void* self, unsigned int maxLights)
{
    origInitGl(self, draw::Lights::effectiveMaxLights(maxLights));
}

void DetourHooks::hookGetLights(const void* ship, const void* person, const double* model, void* suns, void* lights)
{
    origGetLights(ship, person, model, suns, lights);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onGetLights(ship, model, lights);
}

void DetourHooks::hookInteriorAmb(const void* ship, const QString* roomName, float* r, float* g, float* b, bool* sunsBlocked)
{
    origInteriorAmb(ship, roomName, r, g, b, sunsBlocked);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onInteriorAmbient(ship, roomName, r, g, b);
}

void DetourHooks::hookRenderAudio(void* ship, const void* sceneAtom, const double* model, void* al, float fade)
{
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onRenderAudio(ship);
    origRenderAudio(ship, sceneAtom, model, al, fade);
}

void DetourHooks::hookCreateDev(void* ship, void* ari)
{
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onCreateDeviceObjects(ship, ari);
    else
        origCreateDev(ship, ari);
}

void DetourHooks::hookBdCreateDev(void* bd, void* ari)
{
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onBdCreateDeviceObjects(bd, ari);
    else
        origBdCreateDev(bd, ari);
}

void DetourHooks::hookRenderScShader(void* ship, void* shader, void* ari, const double* model, const void* sceneAtom)
{
    origRenderScShader(ship, shader, ari, model, sceneAtom);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onRenderScShader(ship, model);
}

void DetourHooks::hookAtomRenderSc(void* atom, const double* projection, void* ari, void* matrices, const void* sceneAtom,
                                   void* s1, void* s2, void* s3, void* s4, void* s5, void* s6, int pass)
{
    struct AtomRenderGuard
    {
        int prevPass = g_renderPass;
        bool prevHasProj = g_hasRenderProjection;
        double prevProj[16] = {};
        void* prevMatrices = g_renderMatrices;
        const void* prevSceneAtom = g_renderSceneAtom;
        int prevAtomDepth = g_atomRenderDepth;
        int pass;
        AtomRenderGuard(const void* atomPtr, int p, const double* proj, void* mats, const void* scene) : pass(p)
        {
            if (prevHasProj)
                std::memcpy(prevProj, g_renderProjection, sizeof prevProj);
            g_renderPass = pass;
            if (proj && isFinite16(proj)) {
                std::memcpy(g_renderProjection, proj, sizeof g_renderProjection);
                g_hasRenderProjection = true;
            } else {
                g_hasRenderProjection = false;
            }
            g_renderMatrices = mats;
            g_renderSceneAtom = scene;
            ++g_atomRenderDepth;
            if (pass == kRenderPassNear)
                ++g_nearRenderDepth;
            if (ModsRenderLast::owner)
                ModsRenderLast::owner->beginAtomRenderSc(atomPtr, pass, g_hasRenderProjection ? g_renderProjection : nullptr,
                                                         mats, scene, pass == kRenderPassNear && g_nearRenderDepth == 1);
        }
        ~AtomRenderGuard()
        {
            if (pass == kRenderPassNear)
                --g_nearRenderDepth;
            g_atomRenderDepth = prevAtomDepth;
            g_renderMatrices = prevMatrices;
            g_renderSceneAtom = prevSceneAtom;
            g_renderPass = prevPass;
            g_hasRenderProjection = prevHasProj;
            if (prevHasProj)
                std::memcpy(g_renderProjection, prevProj, sizeof g_renderProjection);
            if (ModsRenderLast::owner)
                ModsRenderLast::owner->endAtomRenderSc(prevPass, prevHasProj ? prevProj : nullptr, prevMatrices, prevSceneAtom);
        }
    } guard(atom, pass, projection, matrices, sceneAtom);

    origAtomRenderSc(atom, projection, ari, matrices, sceneAtom, s1, s2, s3, s4, s5, s6, pass);
    if (ModsRenderLast::owner && pass == kRenderPassNear && g_nearRenderDepth == 1)
        ModsRenderLast::owner->onAtomRenderScAfter(projection, matrices, sceneAtom, pass);
}

void DetourHooks::hookEndSunShadow(void* glsl, const void* cascadesA, const void* cascadesB)
{
    origEndSunShadow(glsl, cascadesA, cascadesB);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onEndSunShadow(cascadesA, cascadesB);
}

void DetourHooks::hookEndLightShadow(void* glsl, const void* lightShadows)
{
    origEndLightShadow(glsl, lightShadows);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onEndLightShadow(lightShadows);
}

void DetourHooks::hookGlobeShadowDepth(void* globe, void* ari, void* matrices, const void* sceneAtom, void* passData)
{
    origGlobeShadowDepth(globe, ari, matrices, sceneAtom, passData);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onWorldShadowDepth(globe, passData, matrices);
}

void DetourHooks::hookRingShadowDepth(void* ring, void* ari, void* matrices, const void* sceneAtom, void* passData)
{
    origRingShadowDepth(ring, ari, matrices, sceneAtom, passData);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onWorldShadowDepth(ring, passData, matrices);
}

void DetourHooks::hookRenderInteractPrompt(void* designerView)
{
    origRenderInteractPrompt(designerView);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onRenderInteractPrompt(designerView);
}

void DetourHooks::hookSetRenderLights(void* atom, void* re, const void* sunsList, const void* lightsList, float ambientLight)
{
    origSetRenderLights(atom, re, sunsList, lightsList, ambientLight);
    if (ModsRenderLast::owner)
        ModsRenderLast::owner->onSetRenderLights(atom, sunsList, lightsList, ambientLight);
}
#endif

} // namespace

QObject* DrydockModsPlugin::create(const QString& key, const QString& specification)
{
    Q_UNUSED(specification);
    if (key.compare(QLatin1String("drydockmods"), Qt::CaseInsensitive) != 0)
        return nullptr;
    return new ModsHook;
}
