// SPDX-License-Identifier: MIT
// Player gaze/view query and non-pausing interact/dialogue key hooks (OSM API 1.3, uses: "ui").
#pragma once

#include "osm.h"

#include <QMutex>

#include <cstdint>
#include <functional>
#include <memory>

class Binding;
class QObject;

namespace draw {
class NpcHud;
}

namespace game {

class PlayerInput
{
public:
    // DaPerson::m_Pos sits at the body pivot/hip (c_OriginAtHead == 0, dacreature.cpp:61,8327); eyes sit ~2.5 ft above pivot.
    static constexpr double kEyeHeightFt = 2.5;
    static constexpr double kMaxFirstPersonEyeOffsetFt = 3.5;

    using UiEventFn = std::function<void(uint32_t kind, uint32_t actorId, uint32_t choice)>;
    using UiOwnedEventFn = std::function<void(const QString& ownerMod, uint32_t kind, uint32_t actorId, uint32_t choice)>;

    struct InteractDecision
    {
        bool consume = false;
        bool emitInteract = false;
        uint32_t actorId = 0;
    };

    struct KeyDecision
    {
        bool consume = false;
        bool emitEvent = false;
        bool closeCard = false;
        uint32_t eventKind = 0;
        uint32_t actorId = 0;
        uint32_t choice = 0;
    };

    PlayerInput();
    ~PlayerInput();
    PlayerInput(const PlayerInput&) = delete;
    PlayerInput& operator=(const PlayerInput&) = delete;

    void bind(const Binding& game);
    void clearBinding();
    void setHooks(draw::NpcHud* hud, UiEventFn emitUiEvent);
    void setOwnedHooks(draw::NpcHud* hud, UiOwnedEventFn emitUiEvent);
    void setFallbackInteractKey(int qtKey);
    int fallbackInteractKey() const;

    uint32_t playerView(OsmPlayerView* out) const;
    void onRenderInteractPrompt(void* designerView);
    // Where the player stands in the ship, building or world: 16 numbers column by column, or null for nowhere (open space).
    void setPlace(uint32_t frameKind, uint32_t frameHandle, const double* pose);
    // Exact camera modelview matrix (column-major, P_eye = M * P_local) for the active frame so eye/look include camera pitch.
    void setCameraFrame(uint32_t frameKind, uint32_t frameHandle, const double* modelColMajor);

    // Event-filter lifecycle and state update helpers (thread-safe, headless-testable).
    void installEventFilterOn(QObject* view);
    void removeEventFilter();
    void updatePlayerView(const OsmPlayerView& view);
    void setAutoDismissState(bool inCombat, bool modalUiOpen);
    void evaluateAutoDismiss();
    void setInteractPromptOffsetsForTest(int lockOffset, int promptOffset);

    // Pure-data testable event decision helpers.
    static bool isAllowedFallbackKey(int qtKey);
    static InteractDecision decideInteractE(bool ePressed,
                                            bool hasValidStockPromptRead,
                                            bool stockPromptEmpty,
                                            bool npcPromptActive,
                                            uint32_t npcActorId,
                                            bool cardOpen);
    static KeyDecision decideKeyEvent(int qtKey,
                                      bool isPress,
                                      bool isAutoRepeat,
                                      int fallbackKey,
                                      bool cardOpen,
                                      uint32_t cardActorId,
                                      bool npcPromptActive,
                                      uint32_t npcActorId,
                                      bool hasValidStockPromptRead,
                                      bool stockPromptEmpty);

private:
    class KeyFilter;

    bool readStockPrompt(const void* designerView, bool* outIsEmpty) const;
    bool handleKeyEvent(int qtKey, bool isAutoRepeat);

    mutable QMutex m_lock;
    bool m_bound = false;
    int m_interactPromptLockOffset = 0;
    int m_interactPromptOffset = 0;

    draw::NpcHud* m_hud = nullptr;
    UiEventFn m_emitUiEvent;
    UiOwnedEventFn m_emitOwnedUiEvent;
    int m_fallbackKey = 0; // Initialized to Qt::Key_B in constructor.

    bool m_hasView = false;
    OsmPlayerView m_view = {};
    bool m_hasCameraFrame = false;
    uint32_t m_camFrameKind = 0u;
    uint32_t m_camFrameHandle = 0u;
    float m_camEye[3] = {};
    float m_camLook[3] = {};
    bool m_inCombat = false;
    bool m_modalUiOpen = false;

    bool m_hasStockPromptState = false;
    bool m_lastStockPromptEmpty = false;

    std::unique_ptr<KeyFilter> m_filter;
};

} // namespace game
