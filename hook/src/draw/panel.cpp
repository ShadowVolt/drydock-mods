// SPDX-License-Identifier: MIT
#include "panel.h"

#include "modlimits.h"
#include "osm.h"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace draw {

namespace {

QColor colorOf(uint32_t rgba)
{
    return QColor(int((rgba >> 24) & 0xffu), int((rgba >> 16) & 0xffu), int((rgba >> 8) & 0xffu), int(rgba & 0xffu));
}

bool finiteAll(const float* v, int n)
{
    for (int i = 0; i < n; ++i)
        if (!std::isfinite(v[i]))
            return false;
    return true;
}

} // namespace

bool Step::operator==(const Step& o) const
{
    if (kind != o.kind || rgba != o.rgba || align != o.align || text != o.text || xy != o.xy)
        return false;
    for (int i = 0; i < 5; ++i)
        if (v[i] != o.v[i])
            return false;
    return picture == o.picture;
}

QSize panelSize(float widthFt, float heightFt)
{
    constexpr int most = limits::kPanelLongSide;
    constexpr int least = 16;
    if (!std::isfinite(widthFt) || !std::isfinite(heightFt) || !(widthFt > 0.f) || !(heightFt > 0.f))
        return QSize(least, least);
    const double w = double(widthFt), h = double(heightFt);
    if (w >= h)
        return QSize(most, std::clamp(int(std::lround(double(most) * h / w)), least, most));
    return QSize(std::clamp(int(std::lround(double(most) * w / h)), least, most), most);
}

QImage paint(const Steps& steps, QSize size)
{
    const int width = std::max(1, size.width());
    const int height = std::max(1, size.height());
    QImage image(width, height, QImage::Format_RGBA8888);
    image.fill(colorOf(steps.ground));

    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const int count = std::min(steps.steps.size(), int(limits::kSteps));
    for (int i = 0; i < count; ++i) {
        const Step& s = steps.steps[i];
        switch (s.kind) {
        case Step::Rect: {
            if (!finiteAll(s.v, 5) || !(s.v[2] > 0.f) || !(s.v[3] > 0.f))
                break;
            const QRectF rect(double(s.v[0]), double(s.v[1]), double(s.v[2]), double(s.v[3]));
            const double r = std::clamp(double(s.v[4]), 0.0, std::min(rect.width(), rect.height()) * 0.5);
            p.setPen(Qt::NoPen);
            p.setBrush(colorOf(s.rgba));
            if (r > 0.0)
                p.drawRoundedRect(rect, r, r);
            else
                p.drawRect(rect);
            break;
        }
        case Step::Line: {
            if (!finiteAll(s.v, 5) || !(s.v[4] > 0.f))
                break;
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(colorOf(s.rgba), double(s.v[4]), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(double(s.v[0]), double(s.v[1])), QPointF(double(s.v[2]), double(s.v[3])));
            break;
        }
        case Step::Shape: {
            const int pairs = s.xy.size() / 2;
            if (pairs < 3 || !finiteAll(s.xy.constData(), pairs * 2))
                break;
            QPainterPath path;
            path.setFillRule(Qt::OddEvenFill);
            path.moveTo(double(s.xy[0]), double(s.xy[1]));
            for (int k = 1; k < pairs; ++k)
                path.lineTo(double(s.xy[k * 2]), double(s.xy[k * 2 + 1]));
            path.closeSubpath();
            p.setPen(Qt::NoPen);
            p.setBrush(colorOf(s.rgba));
            p.drawPath(path);
            break;
        }
        case Step::Text: {
            if (!finiteAll(s.v, 3) || !(s.v[2] > 0.f) || s.text.isEmpty())
                break;
            QFont font(QStringLiteral("Arial"));
            font.setPixelSize(std::max(1, int(std::lround(double(s.v[2])))));
            font.setBold((s.align & OSM_BOLD) != 0);
            p.setFont(font);
            p.setPen(colorOf(s.rgba));
            const QFontMetricsF fm(font);
            double x = double(s.v[0]);
            const uint32_t where = s.align & 3u;
            if (where == OSM_AT_MIDDLE)
                x -= fm.horizontalAdvance(s.text) * 0.5;
            else if (where == OSM_AT_RIGHT)
                x -= fm.horizontalAdvance(s.text);
            p.drawText(QPointF(x, double(s.v[1])), s.text);
            break;
        }
        case Step::Pixels: {
            if (!s.picture.isNull())
                p.drawImage(QRectF(0, 0, width, height), s.picture);
            break;
        }
        }
    }
    return image;
}

} // namespace draw
