// SPDX-License-Identifier: MIT
// A hologram: what a mod gave between osm_scene_begin and osm_scene_end, and the triangles it is drawn with. Drydock draws the same pieces with
// three.js (packages/app/src/renderer/preview/mod-scene.ts there). Feet, in the display's own frame (api/osm.h, OsmDisplayInfo).
#pragma once

#include <QHash>
#include <QImage>
#include <QString>
#include <QVector>

#include <cstdint>

namespace draw {

struct Piece
{
    enum Kind : uint8_t { Lines, Points, Mesh, Text, Panel };
    Kind kind = Lines;
    uint32_t rgba = 0;
    float size = 0;              // Lines: width in pixels. Points: size in pixels. Text: feet
    QVector<float> xyz;          // threes. Lines: each two points are one line. Text: the one place. Panel: the corner, the way right, the way up
    QVector<uint32_t> triangles; // Mesh
    uint32_t align = 0;          // Text
    QString text;                // Text

    bool operator==(const Piece& o) const;
};

struct Scene
{
    QVector<Piece> pieces; // limits::kPoints over all of them
    bool hasPanel() const; // osm_scene_panel: then the panel's picture isn't on the face
    bool operator==(const Scene& o) const { return pieces == o.pieces; }
};

// A sheet of the letters used so far, white on clear, in Arial and Arial bold, painted with QPainter. It grows as new letters come.
class Letters
{
public:
    struct Letter
    {
        float uv[4];    // left, top, right, bottom in the sheet, 0 to 1
        float box[4];   // the same corners from the pen, in shares of the font's size, y up
        float forward;  // how far the pen goes on
    };
    Letter of(uint letter, bool bold);
    const QImage& sheet() const { return m_sheet; }
    int changed() const { return m_changed; } // counts up when the sheet has to be uploaded again

private:
    QHash<quint64, Letter> m_letters;
    QImage m_sheet;
    int m_changed = 0;
    int m_penX = 1;
    int m_penY = 1;
    int m_rowH = 0;
};

// A corner as the shaders take it.
struct Corner
{
    float at[3];     // in the scene, feet
    float to[3];     // Lines: the other end of the line, to find its direction on the screen
    float across[2]; // how far from `at` on the screen: in pixels, and in feet for a Text
    float uv[2];     // Points: the place in the dot, -1 to 1. Text: in the sheet of letters. Panel: in the display's picture
    uint8_t rgba[4];
};

// One run of triangles with one way to draw it.
struct Batch
{
    Piece::Kind kind = Piece::Lines;
    QVector<Corner> corners; // three a triangle
};

// In the order of the pieces, which is the order they are drawn in, later over earlier (api/osm.h, "What lies over what"). Neighbors of one kind can go together. It needs no graphics.
QVector<Batch> batchesOf(const Scene& scene, Letters* letters);

} // namespace draw
