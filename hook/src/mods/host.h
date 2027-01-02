// SPDX-License-Identifier: MIT
// What the API's calls do in the game, for one mod. The mod's table (OsmHost) has this object as its `self`, so every call says whose it is, on any thread and
// inside a mixin too.
#pragma once

#include "draw/actors.h"
#include "draw/lights.h"
#include "draw/npc_hud.h"
#include "draw/panel.h"
#include "draw/particles.h"
#include "draw/parts.h"
#include "draw/scene.h"
#include "draw/viewscreen.h"
#include "game/audio.h"
#include "game/building.h"
#include "game/hull.h"
#include "game/music.h"
#include "game/player_input.h"
#include "game/server_actors.h"
#include "game/ship.h"
#include "game/starmap.h"
#include "game/world_nav.h"
#include "manifest.h"
#include "osm.h"
#include "osm_native.h"
#include "packs.h"
#include "storage.h"

#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>

#include <atomic>
#include <functional>

namespace core {
class Mixins; // core/mixins.h
}

namespace mods {

// What a mod has drawn on one of its displays.
struct Drawn
{
    draw::Steps steps;
    draw::Scene scene;
    uint32_t panelDrawing = 0, sceneDrawing = 0; // count up at each end; 0: nothing of it was drawn yet
};

class Host
{
public:
    struct Needs
    {
        // Null where there are none, as in tests: then the calls answer 0.
        ship::Ships* ships = nullptr;
        ship::Hulls* hulls = nullptr;
        core::Mixins* mixins = nullptr;
        game::Audio* audio = nullptr;
        game::MusicPlayer* music = nullptr;
        game::StarMap* starmap = nullptr;
        game::Buildings* buildings = nullptr;
        draw::Lights* lights = nullptr;
        draw::Particles* particles = nullptr;
        draw::Parts* parts = nullptr;
        draw::Viewscreen* viewscreen = nullptr;
        Packs* packs = nullptr;
        // API 1.3 subsystems
        Storage* storage = nullptr;
        game::WorldNav* worldNav = nullptr;
        game::ServerActors* serverActors = nullptr;
        draw::Actors* actors = nullptr;
        draw::NpcHud* npcHud = nullptr;
        game::PlayerInput* playerInput = nullptr;
        std::function<double()> now;              // monotonic seconds for watchdogs
        QHash<QString, QString> options;          // what the player chose (mods.json); the rest by default
        std::function<void(const QString&)> log;  // from any thread; the mod's id goes before the line here
    };
    Host(const Manifest& mod, Needs needs);
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    const OsmHost* table() const { return &m_table; }
    const OsmNative* native() const { return &m_native; }
    static void reportWasmOver(void* hostSelf, uint32_t kind, const char* call, const char* limit);

    // Which displays the mod may ask about and draw on, and the ship (or building) each is in.
    void opened(OsmDisplay display, OsmShip ship, OsmBuilding building = 0, const float at[3] = nullptr, const float fwd[3] = nullptr);
    void closed(OsmDisplay display);
    // Where the eye is in this picture, in the frame that osm_viewer tells it in; null when it isn't known. Before each draw.
    void seenFrom(OsmDisplay display, const float eye[3]);
    // Replaces runtime option values (thread-safe).
    void setOptions(const QHash<QString, QString>& options);

    // Drawing calls count only between these two, on the thread that called enter(). What was begun and not ended is dropped at leave().
    void enter();
    void leave();

    const Drawn* drawnOn(OsmDisplay display) const;
    const draw::Scene* shipSceneOf(OsmShip ship) const;
    uint32_t paceOf(OsmDisplay display) const; // osm_pace: times a second
    uint32_t shipPaceOf(OsmShip ship) const;   // osm_ship_pace: times a second

    // The actors in this mod's last batch for a frame, and the end of a ship or building that the game no longer shows.
    uint32_t submittedTo(uint32_t frameKind, uint32_t frameHandle) const;
    void forgetFrame(uint32_t frameKind, uint32_t frameHandle);

private:
    struct Calls;
    friend struct Calls;

    bool may(Use use, const char* call);
    QString folderOptionPath(const char* optionId) const;
    void over(const char* limit);
    void once(const QString& what);
    void say(const QString& line) const;
    double nowSec() const;
    bool inPanel(const char* call);
    bool inScene(const char* call);
    bool inShipScene(const char* call);
    bool isDrawing(OsmDisplay display) const;
    bool stepFits();
    uint32_t pointsThatFit(uint32_t points);
    uint32_t shipPointsThatFit(uint32_t points);
    void step(const char* call, draw::Step::Kind kind, const float v[5], uint32_t rgba, uint32_t align = 0, const char* text = nullptr);
    void dots(const char* call, draw::Piece::Kind kind, const float* xyz, uint32_t points, float size, uint32_t rgba);
    void shipDots(const char* call, draw::Piece::Kind kind, const float* xyz, uint32_t points, float size, uint32_t rgba);

    const Manifest m_mod;
    Needs m_needs;
    OsmHost m_table = {};
    OsmNative m_native = {};

    struct Place
    {
        OsmShip ship = 0;
        OsmBuilding building = 0;
        uint32_t pace = 0;
        bool isSeen = false;
        float eye[3] = {};
        float at[3] = {};
        float fwd[3] = {0.f, 1.f, 0.f};
    };
    mutable QMutex m_lock; // m_displays, m_shipPaces, m_said, m_submitted
    QHash<OsmDisplay, Place> m_displays;
    QHash<OsmShip, uint32_t> m_shipPaces;
    QSet<QString> m_said;
    QHash<uint64_t, uint32_t> m_submitted; // by frame kind << 32 | handle

    std::atomic<uint32_t> m_inside{0};

    // The drawing thread's alone.
    QHash<OsmDisplay, Drawn> m_drawn;
    QHash<OsmShip, draw::Scene> m_shipScenes;
    OsmDisplay m_panel = 0, m_scene = 0;
    OsmShip m_shipScene = 0;
    draw::Steps m_steps;
    draw::Scene m_pieces;
    draw::Scene m_shipPieces;
    uint32_t m_points = 0, m_indices = 0;
    uint32_t m_shipPoints = 0, m_shipIndices = 0;
};

} // namespace mods
