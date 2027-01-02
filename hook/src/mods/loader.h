// SPDX-License-Identifier: MIT
// Loads the mods and calls them: which run, which display is whose, when each opens, draws and closes.
// The plugin has one, and gives it every ship that the game has just drawn. All of it is on the drawing thread.
#pragma once

#include "crashnote.h"
#include "draw/actors.h"
#include "draw/gl.h"
#include "draw/lights.h"
#include "draw/npc_hud.h"
#include "draw/particles.h"
#include "draw/parts.h"
#include "draw/viewscreen.h"
#include "game/audio.h"
#include "game/building.h"
#include "game/design.h"
#include "game/hull.h"
#include "game/music.h"
#include "game/player_input.h"
#include "game/server_actors.h"
#include "game/ship.h"
#include "game/starmap.h"
#include "game/world_nav.h"
#include "host.h"
#include "manifest.h"
#include "packs.h"
#include "servers.h"
#include "signature.h"
#include "storage.h"
#include "ui/ingame_settings.h"

#include <QDir>
#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>
#include <vector>

class Binding;
class DaSc;

namespace mods {

struct DisplayDef;
class WasmMod;

struct Settings
{
    QStringList off;
    QStringList on;         // API 1.3 opt-in allowlist for mods with default_enabled: false
    QStringList servers;    // private IPv4 addresses alone
    QStringList devFolders; // extra local-only dev mod/pack folders (always loaded unsigned)
    QHash<QString, QString> displayOwners; // unqualified kind -> mod id
    bool hideUnnamedSystems = false;
    QHash<QString, QHash<QString, QString>> options;
};
bool isModEnabled(const Manifest& mod, const Settings& settings);
Settings readSettings(const QByteArray& json, QString* why);
QByteArray writeSettings(const QByteArray& was, const QStringList& off);
QByteArray writeSettings(const QByteArray& was, const QStringList& off, const QStringList& on);

class Loader
{
public:
    Loader(const Binding& game, const QDir& hookFolder, std::function<void(const QString&)> log, const QByteArray& publicKey = QByteArray::fromHex(kModsKeyHex));
    ~Loader();
    Loader(const Loader&) = delete;
    Loader& operator=(const Loader&) = delete;

    void start(const QDir& mods);

    // The game has just drawn this ship.
    void drawn(const DaSc* ship, const double pmv[16]);

    // The game has just drawn a building (D5). Uses facesInBuilding + Buildings::placeOf.
    void buildingDrawn(const void* bd, const float origin[3], const double pmv[16], const QVector<QByteArray>& packedParts, double now, uint32_t designId = 0);
    void buildingDrawn(const void* bd, const double pmv[16], const QVector<QByteArray>& packedParts, bool aboard, uint32_t designId = 0);

    // drawn() without the game and without graphics.
    QVector<draw::Shown> shown(OsmShip ship, const ship::Design& design, const QVector<ship::ShipEvent>& events, const double pmv[16], double now);

    // Invokes OsmMod.ship_draw for visible/aboard non-cloaked ships (even with zero #osd1- tags).
    void shipDraw(OsmShip ship, double now, bool aboard = true, bool cloakedExternal = false);

    // What has to go on with time, whether or not a ship is in view: voices, music, particles, ships that are gone. Any number of times a frame.
    void tick();

    // Invokes OsmMod.world_tick once per world render frame even when no ship is in view.
    void worldTick(double now);

    // Invokes OsmMod.building_draw for visible buildings during world/building rendering.
    void buildingDraw(OsmBuilding building, double now);

    // Dispatches OSM_EVENT_INTERACT / OSM_EVENT_UI_CHOICE strictly to the owning mod holding UseUi (fail-closed).
    void dispatchUiEvent(const QString& ownerMod, uint32_t kind, uint32_t actorId, uint32_t choice);
    void dispatchUiEvent(uint32_t kind, uint32_t actorId, uint32_t choice);

    // Reloads mods.json and propagates hideUnnamedSystems, displayOwners, and live mod options.
    void reloadSettings();

    // Lists loaded mods / packs for ui::InGameSettings.
    QVector<ui::ModEntry> modEntries() const;
    QVector<ui::PackEntry> packEntries() const;

    // Test helper: registers an in-process synthetic code mod without loading a DLL/SO.
    void registerModForTest(const Manifest& manifest, const OsmMod& calls);

    void stopMod(const QString& modId);
    void stop();

    core::Mixins* mixins() const;
    QStringList running() const;
    // For the log: does a running mod draw actors, and how many are in the last batches for a frame.
    bool drawsActors() const;
    uint32_t submittedTo(uint32_t frameKind, uint32_t frameHandle) const;
    OsmShip shipHandle(const DaSc* ship) const;
    double nowSec() const;
    ship::Ships* ships() const { return m_ships.get(); }
    Packs* packs() { return &m_packs; }
    game::Audio* audio() { return &m_audio; }
    game::MusicPlayer* music() { return &m_music; }
    game::StarMap* starmap() { return &m_starmap; }
    game::Buildings* buildings() { return &m_buildings; }
    draw::Lights* lights() { return &m_lights; }
    draw::Particles* particles() { return &m_particles; }
    draw::Parts* parts() { return &m_parts; }
    draw::Viewscreen* viewscreen() { return &m_viewscreen; }
    Storage* storage() { return &m_storage; }
    game::WorldNav* worldNav() { return &m_worldNav; }
    game::ServerActors* serverActors() { return &m_serverActors; }
    draw::Actors* actors() { return &m_actors; }
    draw::NpcHud* npcHud() { return &m_npcHud; }
    game::PlayerInput* playerInput() { return &m_playerInput; }

private:
    struct Running
    {
        Manifest manifest;
        Signed isSigned = Signed::No;
        QString signerLabel;
        OsmMod calls = {};
        std::unique_ptr<WasmMod> wasm;
        std::unique_ptr<Host> host;
        QElapsedTimer since;
        bool isOut = false;
    };
    struct Open
    {
        OsmDisplay display = 0;
        Running* mod = nullptr;
        const DisplayDef* packDef = nullptr; // non-null for declarative displays.json packs
        draw::Steps packSteps;
        uint32_t packDrawing = 0;
        ship::Face face;
        bool hologram = false;
        uint32_t pace = 0;
        double drawn = 0, next = 0;
    };
    struct ShipDrawPace
    {
        uint32_t pace = 0;
        double drawn = 0, next = 0;
    };
    struct OnShip
    {
        uint32_t design = 0;
        int parts = -1;
        uint32_t hiddenGen = 0;
        QVector<Open> displays;
    };
    struct Found
    {
        QDir folder;
        Manifest manifest;
        Signed isSigned = Signed::No;
        QString signerLabel;
    };

    template <class F> void call(Running& mod, F&& f);
    template <class F> void callWasm(Running& mod, F&& f);
    void stopModResources(const QString& id);

    void readFolder();
    void applyPrivacySettings();
    ship::Kinds currentKinds() const;
    void refreshRuntimeHiddenPrefixes();
    QHash<QString, QString> resolveOptionsFor(const Manifest& mod) const;
    std::vector<Found> find(const QDir& mods);
    bool blockServers(const std::vector<Found>& found);
    bool load(Running& mod, const QDir& folder, QString* why);
    Running* modFor(const QString& kind, const QString& tagId = QString()) const;

    void draw(const DaSc* ship, const double pmv[16]);
    void openAndClose(OsmShip ship, const ship::Design& design, const double* eye);
    void closeAllBuilding(OsmBuilding building, bool forgetHandle = true);
    void giveEvents(const QVector<ship::ShipEvent>& events);
    bool wantsContacts(const ship::Design& design) const;
    void closeAll(OsmShip ship);
    void forget(const QVector<OsmShip>& gone);
    void idle();

    const Binding& m_game;
    QDir m_folder;
    std::function<void(const QString&)> m_log;
    const QByteArray m_publicKey;
    const bool m_useTrustedKeys;
    const uint32_t m_thread;
    Settings m_settings;
    CrashNote m_note;
    std::unique_ptr<core::Mixins> m_mixins;
    std::unique_ptr<Servers> m_servers;
    std::unique_ptr<ship::Ships> m_ships;
    std::unique_ptr<ship::Hulls> m_hulls;
    std::unique_ptr<ship::DesignBook> m_designs;
    Packs m_packs;
    game::Audio m_audio;
    game::MusicPlayer m_music;
    game::StarMap m_starmap;
    game::Buildings m_buildings;
    draw::Lights m_lights;
    draw::Particles m_particles;
    draw::Parts m_parts;
    draw::Viewscreen m_viewscreen;
    Storage m_storage;
    game::WorldNav m_worldNav;
    game::ServerActors m_serverActors;
    draw::Actors m_actors;
    draw::NpcHud m_npcHud;
    game::PlayerInput m_playerInput;
    draw::Painter m_painter;
    std::vector<std::unique_ptr<Running>> m_running;
    QVector<Found> m_packMeta;
    QVector<Found> m_skippedMods;
    QHash<OsmShip, OnShip> m_open;
    QHash<OsmBuilding, OnShip> m_openBuildings;
    QHash<QString, QHash<OsmShip, ShipDrawPace>> m_shipDrawPace;
    QHash<QString, QHash<OsmBuilding, double>> m_buildingDrawNext;
    QSet<uint32_t> m_loggedMany;
    QSet<QString> m_runtimeHiddenPrefixes;
    uint32_t m_hiddenGen = 0;
    bool m_designsDirty = false;
    OsmDisplay m_last = 0;
    double m_lastTickSec = 0.0;
    bool m_wantsShips = false;
    bool m_isOff = false;
    QElapsedTimer m_clock;
    QTimer m_idle;
};

} // namespace mods
