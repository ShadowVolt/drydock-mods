// SPDX-License-Identifier: MIT
// Panels and scenes, without a graphics card.
#include "check.h"
#include "draw/gl.h"
#include "draw/lights.h"
#include "draw/panel.h"
#include "draw/particles.h"
#include "draw/parts.h"
#include "draw/scene.h"
#include "modlimits.h"

#include <QColor>
#include <QImage>

#include <cmath>
#include <cstring>
#include <limits>

namespace {

bool closeByte(int a, int b, int tol = 4)
{
    return std::abs(a - b) <= tol;
}

bool pixelIs(const QImage& img, int x, int y, uint32_t rgba, int tol = 4)
{
    const QColor c = img.pixelColor(x, y);
    return closeByte(c.red(), int((rgba >> 24) & 0xff), tol) && closeByte(c.green(), int((rgba >> 16) & 0xff), tol) &&
           closeByte(c.blue(), int((rgba >> 8) & 0xff), tol) && closeByte(c.alpha(), int(rgba & 0xff), tol);
}

void mulRowMajor(const double a[16], const double b[16], double out[16])
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = s;
        }
}

} // namespace

TEST(panel_has_the_right_colors)
{
    draw::Steps steps;
    steps.ground = OSM_RGBA(16, 32, 48, 255);

    draw::Step rect;
    rect.kind = draw::Step::Rect;
    rect.rgba = OSM_RGBA(255, 0, 0, 255);
    rect.v[0] = 10; rect.v[1] = 10; rect.v[2] = 40; rect.v[3] = 30; rect.v[4] = 0;
    steps.steps.append(rect);

    draw::Step rounded;
    rounded.kind = draw::Step::Rect;
    rounded.rgba = OSM_RGBA(0, 255, 0, 255);
    rounded.v[0] = 60; rounded.v[1] = 10; rounded.v[2] = 40; rounded.v[3] = 30; rounded.v[4] = 10;
    steps.steps.append(rounded);

    draw::Step line;
    line.kind = draw::Step::Line;
    line.rgba = OSM_RGBA(0, 0, 255, 255);
    line.v[0] = 20; line.v[1] = 70; line.v[2] = 120; line.v[3] = 70; line.v[4] = 8;
    steps.steps.append(line);

    draw::Step tri;
    tri.kind = draw::Step::Shape;
    tri.rgba = OSM_RGBA(255, 255, 0, 255);
    tri.xy = {140, 50, 190, 50, 165, 10};
    steps.steps.append(tri);

    draw::Step text;
    text.kind = draw::Step::Text;
    text.rgba = OSM_RGBA(255, 255, 255, 255);
    text.v[0] = 160; text.v[1] = 80; text.v[2] = 18;
    text.align = OSM_AT_MIDDLE | OSM_BOLD;
    text.text = QStringLiteral("X");
    steps.steps.append(text);

    const QImage img = draw::paint(steps, QSize(200, 100));
    CHECK(img.size() == QSize(200, 100));
    // 12 named pixels covering ground, rect, rounded rect (interior & cut corner), line (middle & cap), shape, and edges.
    CHECK(pixelIs(img, 2, 2, steps.ground));
    CHECK(pixelIs(img, 195, 95, steps.ground));
    CHECK(pixelIs(img, 30, 25, rect.rgba));
    CHECK(pixelIs(img, 11, 11, rect.rgba));
    CHECK(pixelIs(img, 80, 25, rounded.rgba));
    CHECK(pixelIs(img, 61, 11, steps.ground)); // rounded corner leaves ground
    CHECK(pixelIs(img, 70, 70, line.rgba));
    CHECK(pixelIs(img, 17, 70, line.rgba));     // round cap past x1
    CHECK(pixelIs(img, 122, 70, line.rgba));    // round cap past x2 (pixel center 122.5, symmetric with 17.5)
    CHECK(pixelIs(img, 165, 35, tri.rgba));
    CHECK(pixelIs(img, 145, 15, steps.ground)); // outside triangle
    CHECK(pixelIs(img, 55, 50, steps.ground));
}

TEST(panel_size_scales_and_clamps)
{
    CHECK(draw::panelSize(4.f, 2.f) == QSize(limits::kPanelLongSide, limits::kPanelLongSide / 2));
    CHECK(draw::panelSize(2.f, 4.f) == QSize(limits::kPanelLongSide / 2, limits::kPanelLongSide));
    CHECK(draw::panelSize(100.f, 0.1f) == QSize(limits::kPanelLongSide, 16));
    CHECK(draw::panelSize(0.f, 2.f) == QSize(16, 16));
    CHECK(draw::panelSize(std::numeric_limits<float>::quiet_NaN(), 2.f) == QSize(16, 16));
}

TEST(same_steps_are_uploaded_once)
{
    int puts = 0, drops = 0;
    uint32_t lastWas = 999, nextTex = 1;
    draw::Pictures pics({
        [&](const QImage&, uint32_t was) {
            ++puts;
            lastWas = was;
            return was ? was : nextTex++;
        },
        [&](uint32_t) { ++drops; },
    });

    ship::Face face;
    face.widthFt = 4;
    face.heightFt = 2;
    draw::Steps steps;
    steps.ground = OSM_RGBA(10, 20, 30, 255);
    draw::Shown shown;
    shown.display = 1;
    shown.face = &face;
    shown.steps = &steps;
    shown.panelDrawing = 1;

    CHECK(pics.of(shown) == 1 && puts == 1 && lastWas == 0);
    CHECK(pics.of(shown) == 1 && puts == 1);

    // Same drawing number with changed steps uploads again.
    draw::Steps changed = steps;
    changed.ground = OSM_RGBA(40, 50, 60, 255);
    shown.steps = &changed;
    CHECK(pics.of(shown) == 1 && puts == 2 && lastWas == 1);

    // New drawing number uploads again.
    shown.panelDrawing = 2;
    CHECK(pics.of(shown) == 1 && puts == 3 && lastWas == 1);

    pics.forget(1);
    CHECK(drops == 1);
}

TEST(a_new_context_makes_everything_again)
{
    int puts = 0, drops = 0;
    uint32_t lastWas = 999, nextTex = 10;
    draw::Pictures pics({
        [&](const QImage&, uint32_t was) {
            ++puts;
            lastWas = was;
            return nextTex++;
        },
        [&](uint32_t) { ++drops; },
    });

    draw::Steps steps;
    steps.ground = OSM_RGBA(0, 0, 0, 255);
    draw::Shown shown;
    shown.display = 2;
    shown.steps = &steps;
    shown.panelDrawing = 1;

    CHECK(pics.of(shown) == 10 && puts == 1 && lastWas == 0);
    pics.contextGone();
    CHECK(drops == 0);
    CHECK(pics.of(shown) == 11 && puts == 2 && lastWas == 0);
}

TEST(painter_forget_without_context_is_safe)
{
    draw::Painter painter({});
    painter.forget(42);
    CHECK(!painter.isOff());
}

TEST(scene_becomes_triangles)
{
    draw::Scene scene;

    draw::Piece line;
    line.kind = draw::Piece::Lines;
    line.size = 2.f;
    line.rgba = OSM_RGBA(255, 0, 0, 255);
    line.xyz = {0, 0, 0, 1, 0, 0};
    scene.pieces.append(line);

    draw::Piece pt;
    pt.kind = draw::Piece::Points;
    pt.size = 4.f;
    pt.rgba = OSM_RGBA(0, 255, 0, 255);
    pt.xyz = {1, 2, 3};
    scene.pieces.append(pt);

    draw::Piece mesh;
    mesh.kind = draw::Piece::Mesh;
    mesh.rgba = OSM_RGBA(0, 0, 255, 128);
    mesh.xyz = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    mesh.triangles = {0, 1, 2};
    scene.pieces.append(mesh);

    draw::Piece badMesh = mesh;
    badMesh.triangles = {0, 1, 9}; // out of range: dropped whole
    scene.pieces.append(badMesh);

    draw::Piece text;
    text.kind = draw::Piece::Text;
    text.size = 1.f;
    text.rgba = OSM_RGBA(255, 255, 255, 255);
    text.xyz = {0, 0, 1};
    text.text = QStringLiteral("AB");
    scene.pieces.append(text);

    draw::Piece panel;
    panel.kind = draw::Piece::Panel;
    panel.xyz = {0, 0, 0, 2, 0, 0, 0, 0, 1};
    scene.pieces.append(panel);
    CHECK(scene.hasPanel());

    draw::Letters letters;
    const QVector<draw::Batch> batches = draw::batchesOf(scene, &letters);
    CHECK(batches.size() == 5);
    CHECK(batches[0].kind == draw::Piece::Lines && batches[0].corners.size() == 6);
    CHECK(batches[1].kind == draw::Piece::Points && batches[1].corners.size() == 6);
    CHECK(batches[2].kind == draw::Piece::Mesh && batches[2].corners.size() == 3);
    CHECK(batches[3].kind == draw::Piece::Text && batches[3].corners.size() == 12);
    CHECK(batches[4].kind == draw::Piece::Panel && batches[4].corners.size() == 6);
    CHECK(letters.changed() > 0 && !letters.sheet().isNull());
}

TEST(the_eye_comes_out_of_the_matrix)
{
    const double identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    double eye[3] = {9, 9, 9};
    CHECK(!draw::eyeOf(identity, eye));

    // Standard perspective (row-major) looking down -Z, near=1, far=100, f=1.
    const double proj[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, -101.0 / 99.0, -200.0 / 99.0,
        0, 0, -1, 0,
    };
    const double view[16] = {
        1, 0, 0, -10,
        0, 1, 0, -20,
        0, 0, 1, -30,
        0, 0, 0, 1,
    };
    double pmv[16];
    mulRowMajor(proj, view, pmv);
    CHECK(draw::eyeOf(pmv, eye));
    CHECK(std::fabs(eye[0] - 10.0) < 1e-6 && std::fabs(eye[1] - 20.0) < 1e-6 && std::fabs(eye[2] - 30.0) < 1e-6);

    ship::Face pad;
    pad.level = true;
    std::memcpy(pad.toShip, identity, sizeof identity);
    pad.toShip[3] = 2.0;
    pad.toShip[7] = 5.0;
    pad.toShip[11] = 1.0;
    float local[3] = {};
    draw::eyeAt(pad, eye, local);
    CHECK(std::fabs(local[0] - 8.f) < 1e-4f && std::fabs(local[1] - 15.f) < 1e-4f && std::fabs(local[2] - 29.f) < 1e-4f);
}

TEST(lights_cap_attenuation_and_room_scale_reset)
{
    CHECK(draw::Lights::effectiveMaxLights(8) == 24);
    CHECK(draw::Lights::effectiveMaxLights(32) == 32);
    CHECK(draw::Lights::effectiveMaxLights(200) == 80);

    draw::Lights lights;
    for (uint32_t i = 0; i < 24; ++i) {
        OsmLight l = {};
        l.at[0] = float(i) * 10.f;
        l.rgb[0] = 9.f; // clamped to 4.0
        l.rgb[1] = -2.f; // clamped to 0.0
        l.rgb[2] = 1.f;
        l.range_ft = 10.f;
        l.cos_outer = -1.f;
        lights.set(QStringLiteral("fx"), 1, i, &l);
    }

    const float eye[3] = {0.f, 0.f, 0.f};
    draw::CollectedLight out[24] = {};
    const uint32_t count = lights.collectForShip(1, eye, true, out, 24);
    CHECK(count == draw::Lights::kMaxLightsPerShip);
    CHECK(std::fabs(out[0].at[0] - 0.f) < 1e-4f);
    CHECK(std::fabs(out[15].at[0] - 150.f) < 1e-4f);
    CHECK(std::fabs(out[0].kL - 0.2f) < 1e-4f);
    CHECK(std::fabs(out[0].kQ - 0.12f) < 1e-4f);
    CHECK(std::fabs(out[0].rgb[0] - 4.f) < 1e-4f);
    CHECK(std::fabs(out[0].rgb[1] - 0.f) < 1e-4f);

    lights.roomScale(QStringLiteral("fx"), 1, QString(), 0.f, 0.f, 0.f, 10.0);
    auto mult = lights.roomMultiplier(1, QStringLiteral("Bridge"), 10.5);
    CHECK(mult[0] == 0.f && mult[1] == 0.f && mult[2] == 0.f);
    mult = lights.roomMultiplier(1, QStringLiteral("Bridge"), 11.1);
    CHECK(mult[0] == 1.f && mult[1] == 1.f && mult[2] == 1.f);

    lights.roomScale(QStringLiteral("fx"), 1, QString(), 0.5f, 0.5f, 0.5f, 20.0);
    lights.stopMod(QStringLiteral("fx"));
    mult = lights.roomMultiplier(1, QStringLiteral("Bridge"), 20.1);
    CHECK(mult[0] == 1.f && mult[1] == 1.f && mult[2] == 1.f);
}

TEST(particles_cap_and_step)
{
    draw::Particles ps;
    QVector<OsmParticle> burst(3000);
    for (OsmParticle& p : burst) {
        p = {};
        p.lifetime = 0.5f;
        p.vel[0] = 10.f;
    }
    const uint32_t added = ps.emit(1, burst.constData(), uint32_t(burst.size()));
    CHECK(added == draw::Particles::kMaxParticlesPerShip);
    CHECK(ps.activeCount(1) == draw::Particles::kMaxParticlesPerShip);
    ps.step(0.2);
    CHECK(ps.activeCount(1) == draw::Particles::kMaxParticlesPerShip);
    ps.step(0.2);
    ps.step(0.2);
    CHECK(ps.activeCount(1) == 0);
}

TEST(parts_scope_budget_and_stop_reset)
{
    draw::Parts parts;
    QVector<OsmTaggedPart> reg;
    OsmTaggedPart meshPart = {};
    meshPart.part = 10;
    meshPart.part_type = draw::Parts::kPartTypeMesh;
    std::memcpy(meshPart.group, "#osm1-anim-spin-z-s90", 21);
    OsmTaggedPart doorPart = {};
    doorPart.part = 11;
    doorPart.part_type = 5; // Door: out of scope for Wave 2 hide/meshOf
    reg << meshPart << doorPart;
    parts.registerShipParts(1, reg);

    parts.hide(QStringLiteral("pfx"), 1, 10, true);
    CHECK(parts.isHidden(1, 10));
    CHECK(parts.hasHidden(1));
    parts.hide(QStringLiteral("pfx"), 1, 11, true);
    CHECK(!parts.isHidden(1, 11));
    CHECK(parts.takeRebuildNeeded(1, 1.0));
    draw::PartGeomData geom;
    geom.positions = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    geom.normals = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    geom.uvs = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    geom.indices = {0u, 1u, 2u};
    QHash<uint16_t, draw::PartGeomData> gMap;
    gMap.insert(10, geom);
    parts.registerPartGeometries(1, gMap);
    const OsmMesh m10 = parts.meshOf(QStringLiteral("pfx"), 1, 10);
    CHECK(m10 != 0);
    CHECK(parts.meshOf(QStringLiteral("pfx"), 1, 11) == 0);
    const float idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    parts.drawMesh(QStringLiteral("pfx"), 1, m10, idMat, 0xffffffffu, 0.f);
    CHECK(parts.hasQueuedDraws(1));

    // 120,000 triangles must be refused.
    QVector<float> verts(360000 * 3, 0.f);
    QVector<uint32_t> indices(360000, 0u);
    OsmMeshDesc big = {};
    big.positions = verts.constData();
    big.vertex_count = 360000;
    big.indices = indices.constData();
    big.index_count = 360000;
    CHECK(parts.meshCreate(QStringLiteral("pfx"), &big) == 0);

    parts.stopMod(QStringLiteral("pfx"));
    CHECK(!parts.isHidden(1, 10));
    CHECK(parts.takeRebuildNeeded(1, 2.0));
}
