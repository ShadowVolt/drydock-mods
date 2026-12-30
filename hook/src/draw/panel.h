// SPDX-License-Identifier: MIT
// A panel: the steps that a mod gave between osm_panel_begin and osm_panel_end, and the picture made of them. Drydock paints the
// same steps on a canvas (packages/app/src/renderer/preview/mod-panel.ts there); how each step looks is in api/osm.h.
#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QVector>

#include <cstdint>

namespace draw {

struct Step
{
    enum Kind : uint8_t { Rect, Line, Shape, Text, Pixels };
    Kind kind = Rect;
    uint32_t rgba = 0;  // 0xRRGGBBAA; none for Pixels
    float v[5] = {};    // Rect: x, y, w, h, radius. Line: x1, y1, x2, y2, width. Text: x, y, size
    uint32_t align = 0; // Text
    QVector<float> xy;  // Shape: pairs
    QString text;       // Text
    QImage picture;     // Pixels: RGBA8888

    bool operator==(const Step& o) const;
};

struct Steps
{
    uint32_t ground = 0;
    QVector<Step> steps; // limits::kSteps at the most
    bool operator==(const Steps& o) const { return ground == o.ground && steps == o.steps; }
};

// The size of a face's picture: limits::kPanelLongSide on the long side, the other by the face, 16 at the least.
QSize panelSize(float widthFt, float heightFt);

// RGBA8888, the top row first. Arial; anti-aliased.
QImage paint(const Steps& steps, QSize size);

} // namespace draw
