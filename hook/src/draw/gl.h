// SPDX-License-Identifier: MIT
// Draws the panels and holograms of one ship over the picture that the game has just made of it. On the drawing thread, with the game's
// graphics context current. Every state it touches is put back. A graphics error turns the drawing off for good, with one log line.
#pragma once

#include "game/faces.h"
#include "osm.h"
#include "panel.h"
#include "scene.h"

#include <QHash>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

class QOpenGLContext;
class QOpenGLShaderProgram;

namespace draw {

// One display as it is to be seen now.
struct Shown
{
    OsmDisplay display = 0;
    const ship::Face* face = nullptr;
    bool hologram = false;        // its kind: a panel picture isn't laid on the face
    const Steps* steps = nullptr; // the panel picture, and
    const Scene* scene = nullptr; // the scene that the mod gave last; null for none yet. Without either the painted face stays
    // They count up at each osm_panel_end and osm_scene_end: with the same number nothing is painted or uploaded again.
    uint32_t panelDrawing = 0, sceneDrawing = 0;
    bool hasPartTransform = false;
    float partTransform[16] = {};
};

// The graphics calls of a panel's picture, so that the tests can count uploads without a graphics card.
struct Uploads
{
    std::function<uint32_t(const QImage&, uint32_t was)> put; // answers the texture's name; `was` is the one to write over, 0 for none
    std::function<void(uint32_t)> drop;
};

// Panel pictures by display: paints and uploads one only when its steps have changed.
class Pictures
{
public:
    explicit Pictures(Uploads uploads);
    uint32_t of(const Shown& panel); // the texture's name
    void forget(OsmDisplay display);
    void contextGone(); // the textures went with it: everything is made again, and nothing is dropped

private:
    struct Kept
    {
        uint32_t texture = 0;
        uint32_t drawing = 0;
        Steps steps;
    };
    Uploads m_uploads;
    QHash<OsmDisplay, Kept> m_kept;
};

// The viewer's eye in the ship's frame, in feet: the one place that `pmv` puts at the middle of the picture at no distance. False for a picture without perspective.
bool eyeOf(const double pmv[16], double eye[3]);
// The same in the display's own frame (osm_viewer): Face::displayFrame.
void eyeAt(const ship::Face& face, const double eye[3], float out[3]);

class Painter
{
public:
    explicit Painter(std::function<void(const QString&)> log);
    ~Painter();

    // `pmv`: projection times the ship's own matrix, row by row, from feet in the ship's frame to the clip box, as the game gives its shaders. The displays of one ship, in any
    // order. The panel pictures that lie on faces are drawn first (a kind that is no hologram, and no osm_scene_panel in its scene). Then the scenes, each whole, the one whose face's middle is farthest from the eye first; the pieces of one in the order they were given, later over earlier.
    // All are tested against the depth of the game's picture. Only the panels on faces write their own, last, where they are more than half opaque. The nearest limits::kDisplaysAShip are drawn.
    void drawAll(const QVector<Shown>& shown, const double pmv[16]);
    // Draws ship-frame scenes submitted via osm_ship_scene_* (no display face, identity transform in ship space).
    void drawShipScenes(const QVector<const Scene*>& scenes, const double pmv[16]);

    void forget(OsmDisplay display);
    bool isOff() const { return m_off; }

private:
    bool ready(); // makes the programs, and everything anew in another context
    void turnOff(const QString& why);

    std::function<void(const QString&)> m_log;
    QOpenGLContext* m_context = nullptr;
    std::unique_ptr<Pictures> m_pictures;
    std::unique_ptr<QOpenGLShaderProgram> m_panelProgram, m_pieceProgram;
    Letters m_letters;
    bool m_off = false;
};

} // namespace draw
