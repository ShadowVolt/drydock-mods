// SPDX-License-Identifier: MIT
#include "player_input.h"

#include "core/binding.h"
#include "draw/npc_hud.h"

#include <QCoreApplication>
#include <QEvent>
#include <QKeyEvent>
#include <QMutexLocker>
#include <QObject>
#include <QPointer>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace game {

class PlayerInput::KeyFilter final : public QObject
{
public:
    explicit KeyFilter(PlayerInput* owner) : m_owner(owner) {}

    ~KeyFilter() override
    {
        detach();
    }

    void attach(QObject* view)
    {
        if (m_watched.data() == view)
            return;
        detach();
        if (!view)
            return;
        m_watched = view;
        view->installEventFilter(this);
    }

    void detach()
    {
        if (QObject* v = m_watched.data())
            v->removeEventFilter(this);
        m_watched.clear();
    }

    QObject* watched() const { return m_watched.data(); }

protected:
    bool eventFilter(QObject* obj, QEvent* event) override
    {
        if (!m_owner || !obj || !event || obj != m_watched.data() || event->type() != QEvent::KeyPress)
            return false;
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) != 0)
            return false;
        if (m_owner->handleKeyEvent(ke->key(), ke->isAutoRepeat())) {
            event->accept();
            return true;
        }
        return false;
    }

private:
    PlayerInput* m_owner = nullptr;
    QPointer<QObject> m_watched;
};

PlayerInput::PlayerInput() : m_fallbackKey(Qt::Key_B), m_filter(std::make_unique<KeyFilter>(this)) {}

PlayerInput::~PlayerInput()
{
    removeEventFilter();
}

void PlayerInput::bind(const Binding& game)
{
    QMutexLocker locker(&m_lock);
    const Offsets& at = game.at();
    m_bound = game.build() != nullptr;
    m_interactPromptLockOffset = at.designerInteractPromptLock > 0 ? at.designerInteractPromptLock : 0;
    m_interactPromptOffset = at.designerInteractPrompt > 0 ? at.designerInteractPrompt : 0;
    m_atomPosLockOffset = at.atomPosLock > 0 ? at.atomPosLock : 0;
    m_atomPosMatrixOffset = at.atomPosMatrix > 0 ? at.atomPosMatrix : 0;
    m_atomParentIdOffset = at.atomParentId > 0 ? at.atomParentId : 0;
    m_hasStockPromptState = false;
    m_lastStockPromptEmpty = false;
}

void PlayerInput::clearBinding()
{
    removeEventFilter();
    QMutexLocker locker(&m_lock);
    m_bound = false;
    m_interactPromptLockOffset = 0;
    m_interactPromptOffset = 0;
    m_atomPosLockOffset = 0;
    m_atomPosMatrixOffset = 0;
    m_atomParentIdOffset = 0;
    m_hasView = false;
    m_view = {};
    m_inCombat = false;
    m_modalUiOpen = false;
    m_hasStockPromptState = false;
    m_lastStockPromptEmpty = false;
}

void PlayerInput::setHooks(draw::NpcHud* hud, UiEventFn emitUiEvent)
{
    QMutexLocker locker(&m_lock);
    m_hud = hud;
    m_emitUiEvent = std::move(emitUiEvent);
    m_emitOwnedUiEvent = {};
}

void PlayerInput::setOwnedHooks(draw::NpcHud* hud, UiOwnedEventFn emitUiEvent)
{
    QMutexLocker locker(&m_lock);
    m_hud = hud;
    m_emitOwnedUiEvent = std::move(emitUiEvent);
    m_emitUiEvent = {};
}

bool PlayerInput::isAllowedFallbackKey(int qtKey)
{
    switch (qtKey) {
    case Qt::Key_B:
    case Qt::Key_K:
    case Qt::Key_L:
    case Qt::Key_N:
    case Qt::Key_F6:
    case Qt::Key_F11:
        return true;
    default:
        return false;
    }
}

void PlayerInput::setFallbackInteractKey(int qtKey)
{
    if (!isAllowedFallbackKey(qtKey))
        return;
    QMutexLocker locker(&m_lock);
    m_fallbackKey = qtKey;
}

int PlayerInput::fallbackInteractKey() const
{
    QMutexLocker locker(&m_lock);
    return m_fallbackKey;
}

uint32_t PlayerInput::playerView(OsmPlayerView* out) const
{
    if (!out || out->size < sizeof(uint32_t))
        return 0u;
    OsmPlayerView copy = {};
    {
        QMutexLocker locker(&m_lock);
        if (!m_hasView)
            return 0u;
        copy = m_view;
    }
    const uint32_t copySize = std::min<uint32_t>(out->size, uint32_t(sizeof(OsmPlayerView)));
    copy.size = copySize;
    std::memcpy(out, &copy, copySize);
    return 1u;
}

void PlayerInput::updatePlayerView(const OsmPlayerView& view)
{
    QMutexLocker locker(&m_lock);
    m_view = view;
    m_view.size = uint32_t(sizeof(OsmPlayerView));
    m_view.room_name[sizeof(m_view.room_name) - 1] = '\0';
    m_hasView = true;
}

void PlayerInput::setAutoDismissState(bool inCombat, bool modalUiOpen)
{
    QMutexLocker locker(&m_lock);
    m_inCombat = inCombat;
    m_modalUiOpen = modalUiOpen;
}

void PlayerInput::setInteractPromptOffsetsForTest(int lockOffset, int promptOffset)
{
    QMutexLocker locker(&m_lock);
    m_interactPromptLockOffset = lockOffset > 0 ? lockOffset : 0;
    m_interactPromptOffset = promptOffset > 0 ? promptOffset : 0;
    m_hasStockPromptState = false;
    m_lastStockPromptEmpty = false;
}

void PlayerInput::installEventFilterOn(QObject* view)
{
    if (!m_filter)
        m_filter = std::make_unique<KeyFilter>(this);
    m_filter->attach(view);
}

void PlayerInput::removeEventFilter()
{
    if (m_filter)
        m_filter->detach();
}

bool PlayerInput::readStockPrompt(const void* designerView, bool* outIsEmpty) const
{
    if (outIsEmpty)
        *outIsEmpty = false;
    if (!designerView)
        return false;
    int lockOff = 0;
    int strOff = 0;
    {
        QMutexLocker locker(&m_lock);
        lockOff = m_interactPromptLockOffset;
        strOff = m_interactPromptOffset;
    }
    // Guard zero offsets: refuse lockless or unverified reads of m_InteractPrompt.
    if (lockOff <= 0 || strOff <= 0)
        return false;
    const auto* base = static_cast<const char*>(designerView);
    auto* rwLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(base + lockOff));
    QString text;
    {
        QReadLocker readGuard(rwLock);
        text = *reinterpret_cast<const QString*>(base + strOff);
    }
    if (outIsEmpty)
        *outIsEmpty = text.isEmpty();
    return true;
}

void PlayerInput::readPersonPose(const void* person)
{
    if (!person)
        return;
    int posLockOff = 0;
    int posMatOff = 0;
    int parentIdOff = 0;
    {
        QMutexLocker locker(&m_lock);
        if (!m_bound)
            return;
        posLockOff = m_atomPosLockOffset;
        posMatOff = m_atomPosMatrixOffset;
        parentIdOff = m_atomParentIdOffset;
    }
    if (posLockOff <= 0 || posMatOff <= 0)
        return;

    const auto* base = static_cast<const char*>(person);
    double c16[16] = {};
    {
        auto* rwLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(base + posLockOff));
        QReadLocker readGuard(rwLock);
        std::memcpy(c16, base + posMatOff, sizeof(c16));
    }
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(c16[i]))
            return;
    }

    uint32_t parentId = 0u;
    if (parentIdOff > 0)
        std::memcpy(&parentId, base + parentIdOff, sizeof(parentId));

    const double fx = c16[4], fy = c16[5], fz = c16[6];
    const double ux = c16[8], uy = c16[9], uz = c16[10];
    const double fl = std::sqrt(fx * fx + fy * fy + fz * fz);
    const double ul = std::sqrt(ux * ux + uy * uy + uz * uz);

    QMutexLocker locker(&m_lock);
    m_view.size = uint32_t(sizeof(OsmPlayerView));
    m_view.parent_handle = parentId;
    m_view.pos[0] = float(c16[12]);
    m_view.pos[1] = float(c16[13]);
    m_view.pos[2] = float(c16[14]);
    const float upX = ul > 1e-6 ? float(ux / ul) : 0.f;
    const float upY = ul > 1e-6 ? float(uy / ul) : 0.f;
    const float upZ = ul > 1e-6 ? float(uz / ul) : 1.f;
    m_view.eye[0] = m_view.pos[0] + upX * 5.2f;
    m_view.eye[1] = m_view.pos[1] + upY * 5.2f;
    m_view.eye[2] = m_view.pos[2] + upZ * 5.2f;
    if (fl > 1e-6) {
        m_view.look[0] = float(fx / fl);
        m_view.look[1] = float(fy / fl);
        m_view.look[2] = float(fz / fl);
    }
    m_hasView = true;
}

void PlayerInput::onRenderInteractPrompt(void* designerView)
{
    bool bound = false;
    {
        QMutexLocker locker(&m_lock);
        bound = m_bound;
    }
    if (bound && designerView && QCoreApplication::instance())
        installEventFilterOn(static_cast<QObject*>(designerView));

    bool isEmpty = false;
    const bool validRead = readStockPrompt(designerView, &isEmpty);
    {
        QMutexLocker locker(&m_lock);
        m_hasStockPromptState = validRead;
        m_lastStockPromptEmpty = validRead && isEmpty;
    }
    evaluateAutoDismiss();
}

void PlayerInput::onUpdateInteract(void* designerView, void* person, void* /*inputs*/, const void* /*targetId*/,
                                   uint32_t /*context*/, bool /*canInteract*/, const void* /*loc*/, int /*mode*/)
{
    bool bound = false;
    {
        QMutexLocker locker(&m_lock);
        bound = m_bound;
    }
    if (bound && designerView && QCoreApplication::instance())
        installEventFilterOn(static_cast<QObject*>(designerView));

    bool isEmpty = false;
    const bool validRead = readStockPrompt(designerView, &isEmpty);
    {
        QMutexLocker locker(&m_lock);
        m_hasStockPromptState = validRead;
        m_lastStockPromptEmpty = validRead && isEmpty;
    }
    readPersonPose(person);
    evaluateAutoDismiss();
}

void PlayerInput::evaluateAutoDismiss()
{
    draw::NpcHud* hud = nullptr;
    UiEventFn emitFn;
    UiOwnedEventFn emitOwnedFn;
    bool hasView = false;
    float pos[3] = {};
    bool inCombat = false;
    bool modalUiOpen = false;
    {
        QMutexLocker locker(&m_lock);
        hud = m_hud;
        emitFn = m_emitUiEvent;
        emitOwnedFn = m_emitOwnedUiEvent;
        hasView = m_hasView;
        if (hasView)
            std::copy_n(m_view.pos, 3, pos);
        inCombat = m_inCombat;
        modalUiOpen = m_modalUiOpen;
    }
    if (!hud)
        return;
    uint32_t dismissedActor = 0u;
    QString ownerMod;
    if (hud->checkAutoDismiss(hasView ? pos : nullptr, inCombat, modalUiOpen,
                              draw::NpcHud::kCardDismissRangeFt, &dismissedActor, &ownerMod)) {
        if (emitOwnedFn)
            emitOwnedFn(ownerMod, OSM_EVENT_UI_CHOICE, dismissedActor, 0u);
        else if (emitFn)
            emitFn(OSM_EVENT_UI_CHOICE, dismissedActor, 0u);
    }
}

PlayerInput::InteractDecision PlayerInput::decideInteractE(bool ePressed,
                                                           bool hasValidStockPromptRead,
                                                           bool stockPromptEmpty,
                                                           bool npcPromptActive,
                                                           uint32_t npcActorId,
                                                           bool cardOpen)
{
    if (!ePressed || cardOpen || !npcPromptActive || npcActorId == 0u)
        return {};
    if (!hasValidStockPromptRead || !stockPromptEmpty)
        return {};
    return {true, true, npcActorId};
}

PlayerInput::KeyDecision PlayerInput::decideKeyEvent(int qtKey,
                                                     bool isPress,
                                                     bool isAutoRepeat,
                                                     int fallbackKey,
                                                     bool cardOpen,
                                                     uint32_t cardActorId,
                                                     bool npcPromptActive,
                                                     uint32_t npcActorId,
                                                     bool hasValidStockPromptRead,
                                                     bool stockPromptEmpty)
{
    if (!isPress || isAutoRepeat)
        return {};

    // Dialogue card open: intercept ONLY 1-4 and Esc; never consume F/T/H or other keys.
    if (cardOpen) {
        switch (qtKey) {
        case Qt::Key_1: return {true, true, false, OSM_EVENT_UI_CHOICE, cardActorId, 1u};
        case Qt::Key_2: return {true, true, false, OSM_EVENT_UI_CHOICE, cardActorId, 2u};
        case Qt::Key_3: return {true, true, false, OSM_EVENT_UI_CHOICE, cardActorId, 3u};
        case Qt::Key_4: return {true, true, false, OSM_EVENT_UI_CHOICE, cardActorId, 4u};
        case Qt::Key_Escape: return {true, true, true, OSM_EVENT_UI_CHOICE, cardActorId, 0u};
        default: return {};
        }
    }

    // No card open: 1-4 and Esc pass through untouched; handle E and allowed fallback interact key.
    if (qtKey == Qt::Key_E) {
        const InteractDecision d = decideInteractE(true, hasValidStockPromptRead, stockPromptEmpty,
                                                   npcPromptActive, npcActorId, false);
        if (!d.consume)
            return {};
        return {true, d.emitInteract, false, OSM_EVENT_INTERACT, d.actorId, 0u};
    }

    if (isAllowedFallbackKey(fallbackKey) && qtKey == fallbackKey && npcPromptActive && npcActorId != 0u)
        return {true, true, false, OSM_EVENT_INTERACT, npcActorId, 0u};

    return {};
}

bool PlayerInput::handleKeyEvent(int qtKey, bool isAutoRepeat)
{
    draw::NpcHud* hud = nullptr;
    UiEventFn emitFn;
    UiOwnedEventFn emitOwnedFn;
    int fallbackKey = Qt::Key_B;
    bool hasStockRead = false;
    bool stockEmpty = false;
    bool bound = false;
    {
        QMutexLocker locker(&m_lock);
        hud = m_hud;
        emitFn = m_emitUiEvent;
        emitOwnedFn = m_emitOwnedUiEvent;
        fallbackKey = m_fallbackKey;
        hasStockRead = m_hasStockPromptState;
        stockEmpty = m_lastStockPromptEmpty;
        bound = m_bound;
    }

    if (!hud)
        return false;

    // Guard against dangling view pointers: read live only from the QPointer-tracked widget.
    QObject* liveView = (bound && m_filter) ? m_filter->watched() : nullptr;
    if (qtKey == Qt::Key_E && bound && liveView) {
        bool liveEmpty = false;
        if (readStockPrompt(liveView, &liveEmpty)) {
            hasStockRead = true;
            stockEmpty = liveEmpty;
        }
    }

    const draw::NpcHud::CardEntry card = hud->activeCard();
    const bool cardOpen = card.cardId != 0u;
    const uint32_t cardActor = cardOpen ? card.actorId : 0u;
    const draw::NpcHud::PromptEntry prompt = hud->activePrompt();
    const uint32_t promptActor = prompt.actorId;
    const bool promptActive = promptActor != 0u;

    const KeyDecision d = decideKeyEvent(qtKey, true, isAutoRepeat, fallbackKey,
                                         cardOpen, cardActor, promptActive, promptActor,
                                         hasStockRead, stockEmpty);
    if (cardOpen && d.eventKind == OSM_EVENT_UI_CHOICE && d.choice > 0u && d.choice > card.choiceCount)
        return false;
    QString ownerMod = cardOpen ? card.modId : prompt.modId;
    if (d.closeCard && !hud->dismissCardIfId(card.cardId, &ownerMod))
        return false;
    if (d.emitEvent) {
        if (emitOwnedFn)
            emitOwnedFn(ownerMod, d.eventKind, d.actorId, d.choice);
        else if (emitFn)
            emitFn(d.eventKind, d.actorId, d.choice);
    }
    return d.consume;
}

} // namespace game
