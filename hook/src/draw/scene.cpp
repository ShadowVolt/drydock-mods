// SPDX-License-Identifier: MIT
#include "scene.h"

#include "modlimits.h"
#include "osm.h"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace draw {

namespace {

constexpr int kAtlasSize = 512;
constexpr int kAtlasMax = 4096;
constexpr int kAtlasPad = 2;
constexpr int kAtlasFontPx = 64;

void putRgba(uint32_t rgba, uint8_t out[4])
{
    out[0] = uint8_t((rgba >> 24) & 0xffu);
    out[1] = uint8_t((rgba >> 16) & 0xffu);
    out[2] = uint8_t((rgba >> 8) & 0xffu);
    out[3] = uint8_t(rgba & 0xffu);
}

bool finiteVec3(const float* p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

Batch& batchFor(QVector<Batch>& out, Piece::Kind kind)
{
    if (out.isEmpty() || out.last().kind != kind) {
        Batch b;
        b.kind = kind;
        out.append(b);
    }
    return out.last();
}

Corner makeCorner(const float at[3], const float to[3], float ax, float ay, float u, float v, const uint8_t rgba[4])
{
    Corner c = {};
    c.at[0] = at[0];
    c.at[1] = at[1];
    c.at[2] = at[2];
    c.to[0] = to[0];
    c.to[1] = to[1];
    c.to[2] = to[2];
    c.across[0] = ax;
    c.across[1] = ay;
    c.uv[0] = u;
    c.uv[1] = v;
    std::memcpy(c.rgba, rgba, 4);
    return c;
}

} // namespace

bool Piece::operator==(const Piece& o) const
{
    return kind == o.kind && rgba == o.rgba && size == o.size && xyz == o.xyz && triangles == o.triangles && align == o.align && text == o.text;
}

bool Scene::hasPanel() const
{
    for (const Piece& p : pieces)
        if (p.kind == Piece::Panel)
            return true;
    return false;
}

Letters::Letter Letters::of(uint letter, bool bold)
{
    const quint64 key = quint64(letter) | (bold ? (quint64(1) << 32) : quint64(0));
    const auto existing = m_letters.constFind(key);
    if (existing != m_letters.constEnd())
        return existing.value();

    if (m_sheet.isNull()) {
        m_sheet = QImage(kAtlasSize, kAtlasSize, QImage::Format_RGBA8888);
        m_sheet.fill(Qt::transparent);
        m_penX = kAtlasPad;
        m_penY = kAtlasPad;
        m_rowH = 0;
        ++m_changed;
    }

    QFont font(QStringLiteral("Arial"));
    font.setPixelSize(kAtlasFontPx);
    font.setBold(bold);
    const QFontMetricsF fm(font);
    const QString text = QString::fromUcs4(&letter, 1);
    const QRectF bounds = fm.boundingRect(text);
    const float fs = float(kAtlasFontPx);

    const int leftPx = int(std::floor(bounds.left())) - kAtlasPad;
    const int topPx = int(std::floor(bounds.top())) - kAtlasPad;
    const int rightPx = int(std::ceil(bounds.right())) + kAtlasPad;
    const int bottomPx = int(std::ceil(bounds.bottom())) + kAtlasPad;
    const int cellW = std::max(1, rightPx - leftPx);
    const int cellH = std::max(1, bottomPx - topPx);

    if (m_penX + cellW + kAtlasPad > m_sheet.width()) {
        m_penX = kAtlasPad;
        m_penY += m_rowH + kAtlasPad;
        m_rowH = 0;
    }
    while (m_penY + cellH + kAtlasPad > m_sheet.height() && m_sheet.height() < kAtlasMax) {
        const int oldH = m_sheet.height();
        const int newH = std::min(kAtlasMax, oldH * 2);
        const float scaleV = float(oldH) / float(newH);
        QImage bigger(m_sheet.width(), newH, QImage::Format_RGBA8888);
        bigger.fill(Qt::transparent);
        {
            QPainter copy(&bigger);
            copy.drawImage(0, 0, m_sheet);
        }
        m_sheet = bigger;
        for (Letter& entry : m_letters) {
            entry.uv[1] *= scaleV;
            entry.uv[3] *= scaleV;
        }
    }

    Letter g = {};
    g.forward = float(fm.horizontalAdvance(text)) / fs;
    if (m_penY + cellH + kAtlasPad <= m_sheet.height() && m_penX + cellW + kAtlasPad <= m_sheet.width() && bounds.width() > 0 && bounds.height() > 0) {
        QPainter p(&m_sheet);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        p.setFont(font);
        p.setPen(Qt::white);
        // Place glyph baseline so its bounding box sits at (m_penX, m_penY).
        p.drawText(QPointF(double(m_penX - leftPx), double(m_penY - topPx)), text);

        const float invW = 1.f / float(m_sheet.width());
        const float invH = 1.f / float(m_sheet.height());
        g.uv[0] = float(m_penX) * invW;
        g.uv[1] = float(m_penY) * invH;
        g.uv[2] = float(m_penX + cellW) * invW;
        g.uv[3] = float(m_penY + cellH) * invH;

        // Relative to pen on baseline, y up.
        g.box[0] = float(leftPx) / fs;
        g.box[1] = float(-topPx) / fs;
        g.box[2] = float(rightPx) / fs;
        g.box[3] = float(-bottomPx) / fs;

        m_penX += cellW + kAtlasPad;
        m_rowH = std::max(m_rowH, cellH);
        ++m_changed;
    }

    m_letters.insert(key, g);
    return g;
}

QVector<Batch> batchesOf(const Scene& scene, Letters* letters)
{
    QVector<Batch> out;
    const float zero[3] = {0.f, 0.f, 0.f};

    for (const Piece& p : scene.pieces) {
        uint8_t rgba[4];
        putRgba(p.rgba, rgba);

        switch (p.kind) {
        case Piece::Lines: {
            if (!std::isfinite(p.size) || !(p.size > 0.f))
                break;
            const float half = std::max(0.5f, p.size * 0.5f);
            const int segments = p.xyz.size() / 6;
            if (segments <= 0)
                break;
            Batch& b = batchFor(out, Piece::Lines);
            for (int i = 0; i < segments; ++i) {
                const float* p0 = p.xyz.constData() + i * 6;
                const float* p1 = p0 + 3;
                if (!finiteVec3(p0) || !finiteVec3(p1))
                    continue;
                // Perpendicular direction uses `to - at`, so swapping at/to flips it:
                // -half at p0 and +half at p1 lie on the same screen side.
                const Corner a = makeCorner(p0, p1, 0.f, -half, 0.f, 0.f, rgba);
                const Corner b0 = makeCorner(p0, p1, 0.f, half, 0.f, 1.f, rgba);
                const Corner c = makeCorner(p1, p0, 0.f, -half, 1.f, 1.f, rgba);
                const Corner d = makeCorner(p1, p0, 0.f, half, 1.f, 0.f, rgba);
                b.corners << a << b0 << c << a << c << d;
            }
            if (b.corners.isEmpty())
                out.pop_back();
            break;
        }
        case Piece::Points: {
            if (!std::isfinite(p.size) || !(p.size > 0.f))
                break;
            const float half = std::max(0.5f, p.size * 0.5f);
            const int count = p.xyz.size() / 3;
            if (count <= 0)
                break;
            Batch& b = batchFor(out, Piece::Points);
            for (int i = 0; i < count; ++i) {
                const float* at = p.xyz.constData() + i * 3;
                if (!finiteVec3(at))
                    continue;
                const Corner bl = makeCorner(at, zero, -half, -half, -1.f, -1.f, rgba);
                const Corner br = makeCorner(at, zero, half, -half, 1.f, -1.f, rgba);
                const Corner tr = makeCorner(at, zero, half, half, 1.f, 1.f, rgba);
                const Corner tl = makeCorner(at, zero, -half, half, -1.f, 1.f, rgba);
                b.corners << bl << br << tr << bl << tr << tl;
            }
            if (b.corners.isEmpty())
                out.pop_back();
            break;
        }
        case Piece::Mesh: {
            const uint32_t vertices = uint32_t(p.xyz.size() / 3);
            const int triCount = p.triangles.size() / 3;
            if (vertices == 0 || triCount <= 0)
                break;
            bool valid = true;
            for (uint32_t v = 0; v < vertices && valid; ++v)
                valid = finiteVec3(p.xyz.constData() + v * 3);
            for (int i = 0; i < triCount * 3 && valid; ++i)
                valid = p.triangles[i] < vertices;
            if (!valid)
                break;
            Batch& b = batchFor(out, Piece::Mesh);
            for (int i = 0; i < triCount * 3; ++i) {
                const float* at = p.xyz.constData() + p.triangles[i] * 3;
                b.corners << makeCorner(at, zero, 0.f, 0.f, 0.f, 0.f, rgba);
            }
            break;
        }
        case Piece::Text: {
            if (!letters || p.xyz.size() < 3 || !finiteVec3(p.xyz.constData()) || !std::isfinite(p.size) || !(p.size > 0.f) || p.text.isEmpty())
                break;
            const QVector<uint> cps = p.text.toUcs4();
            const bool bold = (p.align & OSM_BOLD) != 0;
            QVector<Letters::Letter> glyphs;
            glyphs.reserve(cps.size());
            float total = 0.f;
            for (uint cp : cps) {
                const Letters::Letter g = letters->of(cp, bold);
                glyphs.append(g);
                total += g.forward;
            }
            float pen = 0.f;
            const uint32_t where = p.align & 3u;
            if (where == OSM_AT_MIDDLE)
                pen = -total * 0.5f;
            else if (where == OSM_AT_RIGHT)
                pen = -total;

            Batch& b = batchFor(out, Piece::Text);
            const float* at = p.xyz.constData();
            for (const Letters::Letter& g : glyphs) {
                if (g.uv[2] > g.uv[0] && g.uv[3] > g.uv[1]) {
                    const float x0 = (pen + g.box[0]) * p.size;
                    const float yTop = g.box[1] * p.size;
                    const float x1 = (pen + g.box[2]) * p.size;
                    const float yBot = g.box[3] * p.size;
                    const Corner bl = makeCorner(at, zero, x0, yBot, g.uv[0], g.uv[3], rgba);
                    const Corner br = makeCorner(at, zero, x1, yBot, g.uv[2], g.uv[3], rgba);
                    const Corner tr = makeCorner(at, zero, x1, yTop, g.uv[2], g.uv[1], rgba);
                    const Corner tl = makeCorner(at, zero, x0, yTop, g.uv[0], g.uv[1], rgba);
                    b.corners << bl << br << tr << bl << tr << tl;
                }
                pen += g.forward;
            }
            if (b.corners.isEmpty())
                out.pop_back();
            break;
        }
        case Piece::Panel: {
            if (p.xyz.size() < 9 || !finiteVec3(p.xyz.constData()) || !finiteVec3(p.xyz.constData() + 3) || !finiteVec3(p.xyz.constData() + 6))
                break;
            const float* c = p.xyz.constData();
            const float* r = c + 3;
            const float* u = c + 6;
            const float p0[3] = {c[0], c[1], c[2]};
            const float p1[3] = {c[0] + r[0], c[1] + r[1], c[2] + r[2]};
            const float p2[3] = {c[0] + r[0] + u[0], c[1] + r[1] + u[1], c[2] + r[2] + u[2]};
            const float p3[3] = {c[0] + u[0], c[1] + u[1], c[2] + u[2]};
            const uint8_t white[4] = {255, 255, 255, 255};
            Batch& b = batchFor(out, Piece::Panel);
            // QImage row 0 is the top of the panel, which GL uploads at v = 0.
            const Corner bl = makeCorner(p0, zero, 0.f, 0.f, 0.f, 1.f, white);
            const Corner br = makeCorner(p1, zero, 0.f, 0.f, 1.f, 1.f, white);
            const Corner tr = makeCorner(p2, zero, 0.f, 0.f, 1.f, 0.f, white);
            const Corner tl = makeCorner(p3, zero, 0.f, 0.f, 0.f, 0.f, white);
            b.corners << bl << br << tr << bl << tr << tl;
            break;
        }
        }
    }
    return out;
}

} // namespace draw
