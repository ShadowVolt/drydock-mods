// SPDX-License-Identifier: MIT
#include "host.h"

#include "core/mixins.h"
#include "files.h"
#include "modlimits.h"
#include "os/os.h"

#include <QImage>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace mods {

namespace {

QString textOf(const char* text)
{
    if (!text)
        return QString();
    size_t n = strnlen(text, limits::kTextBytes + 1);
    if (n > limits::kTextBytes) {
        n = limits::kTextBytes;
        while (n && (uint8_t(text[n]) & 0xc0) == 0x80)
            n--;
    }
    return QString::fromUtf8(text, int(n));
}

bool isFinite(const float* v, size_t count)
{
    return std::all_of(v, v + count, [](float f) { return std::isfinite(f); });
}

QVector<float> floatsOf(const float* v, size_t count)
{
    QVector<float> all(int(count), 0.f);
    std::memcpy(all.data(), v, count * sizeof(float));
    return all;
}

template <class T> uint32_t give(const QVector<T>& all, T* out, uint32_t stride, uint32_t most)
{
    const uint32_t count = uint32_t(all.size());
    if (out && stride)
        for (uint32_t i = 0; i < std::min(count, most); ++i)
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &all[int(i)], std::min<size_t>(stride, sizeof(T)));
    return count;
}

const char* nameOf(Use use)
{
    switch (use) {
    case UseShip: return "ship";
    case UseContacts: return "contacts";
    case UseEvents: return "events";
    case UsePanels: return "panels";
    case UseHolograms: return "holograms";
    case UseMixins: return "mixins";
    case UseShape: return "shape";
    case UseAudio: return "audio";
    case UseEffects: return "effects";
    case UseLights: return "lights";
    case UseParts: return "parts";
    case UsePacks: return "packs";
    case UseView: return "view";
    case UseStarmap: return "starmap";
    case UseCombat: return "combat";
    case UseMusic: return "music";
    case UseFiles: return "files";
    }
    return "?";
}

const char* const kManySteps = "a panel has more than 4,000 steps";
const char* const kManyPoints = "a scene has more than 20,000 points";
const char* const kManyIndices = "a scene has more than 40,000 triangles";
const char* const kLargePicture = "a finished picture is more than 2,048 pixels wide or high";
static_assert(limits::kSteps == 4000 && limits::kPoints == 20000 && limits::kIndices == 120000 && limits::kPixels == 2048, "the lines above say the limits");

constexpr uint32_t kMaxDecodedDim = 1024u;
constexpr uint64_t kMaxDecodedBytes = 4194304ull; // 1024 * 1024 * 4
constexpr uint32_t kMaxPngInputBytes = 16u * 1024u * 1024u;

uint32_t readBe32(const uint8_t* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void sanitizeUtf8Buffer(char* buf, size_t cap)
{
    if (!buf || cap == 0)
        return;
    const size_t maxBytes = cap - 1;
    size_t n = strnlen(buf, maxBytes);
    if (n > 0 && n == maxBytes && (uint8_t(buf[n - 1]) & 0x80) != 0) {
        // Walk back past any incomplete multi-byte UTF-8 sequence at the boundary.
        size_t i = n;
        while (i > 0 && (uint8_t(buf[i - 1]) & 0xc0) == 0x80)
            --i;
        if (i > 0) {
            const uint8_t lead = uint8_t(buf[i - 1]);
            size_t need = 1;
            if ((lead & 0xe0) == 0xc0) need = 2;
            else if ((lead & 0xf0) == 0xe0) need = 3;
            else if ((lead & 0xf8) == 0xf0) need = 4;
            if (i - 1 + need > maxBytes)
                n = i - 1;
        }
    }
    buf[n] = '\0';
}

} // namespace

struct Host::Calls
{
    static Host* of(void* self) { return static_cast<Host*>(self); }

    static void log(void* self, const char* text) { of(self)->say(textOf(text).replace(QLatin1Char('\n'), QLatin1Char(' ')).replace(QLatin1Char('\r'), QLatin1Char(' '))); }

    static int aboard(void* self, OsmDisplay display)
    {
        Host* h = of(self);
        OsmShip ship = 0;
        {
            QMutexLocker locked(&h->m_lock);
            ship = h->m_displays.value(display).ship;
        }
        return ship && h->m_needs.ships && h->m_needs.ships->aboard(ship);
    }

    static int viewer(void* self, OsmDisplay display, float* eye)
    {
        Host* h = of(self);
        if (!eye)
            return 0;
        QMutexLocker locked(&h->m_lock);
        const Place place = h->m_displays.value(display);
        std::copy_n(place.eye, 3, eye);
        return place.isSeen;
    }

    static int shipState(void* self, OsmShip ship, OsmShipState* out)
    {
        Host* h = of(self);
        if (!out || out->size < sizeof(uint32_t))
            return 0;
        const uint32_t size = std::min(out->size, uint32_t(sizeof(OsmShipState)));
        OsmShipState state = {};
        const bool known = h->may(UseShip, "osm_ship_state") && h->m_needs.ships && h->m_needs.ships->state(ship, &state);
        if (!known)
            state = {};
        state.size = size;
        std::memcpy(out, &state, size);
        return known;
    }

    static uint32_t systems(void* self, OsmShip ship, OsmSystem* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseShip, "osm_systems") && h->m_needs.ships ? give(h->m_needs.ships->systems(ship), out, stride, most) : 0;
    }

    static uint32_t stations(void* self, OsmShip ship, OsmStation* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseShip, "osm_stations") && h->m_needs.ships ? give(h->m_needs.ships->stations(ship), out, stride, most) : 0;
    }

    static uint32_t contacts(void* self, OsmShip ship, OsmContact* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        uint32_t source = 0;
        return h->may(UseContacts, "osm_contacts") && h->m_needs.ships ? give(h->m_needs.ships->contacts(ship, &source), out, stride, most) : 0;
    }

    static uint32_t contactsSource(void* self, OsmShip ship)
    {
        Host* h = of(self);
        uint32_t source = 0;
        if (h->may(UseContacts, "osm_contacts_source") && h->m_needs.ships)
            h->m_needs.ships->contacts(ship, &source);
        return source;
    }

    static uint32_t shipTriangles(void* self, OsmShip ship, uint32_t first, float* xyz, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseShape, "osm_ship_triangles") && h->m_needs.hulls ? h->m_needs.hulls->triangles(ship, first, xyz, xyz ? most : 0) : 0;
    }

    static int option(void* self, const char* id, char* out, uint32_t most)
    {
        Host* h = of(self);
        if (out && most)
            out[0] = 0;
        const QString wanted = textOf(id);
        for (const Option& o : h->m_mod.options) {
            if (o.id != wanted)
                continue;
            QString chosen;
            {
                QMutexLocker locked(&h->m_lock);
                chosen = h->m_needs.options.value(o.id);
            }
            if (o.type == QLatin1String("folder")) {
                // D6: never leak the OS path to mods — return "1"/1 when configured, ""/0 when unset.
                if (chosen.trimmed().isEmpty())
                    return 0;
                if (out && most) {
                    if (most > 1) {
                        out[0] = '1';
                        out[1] = 0;
                    } else {
                        out[0] = 0;
                    }
                }
                return 1;
            }
            QByteArray value;
            if (o.type == QLatin1String("pack-ref")) {
                bool valid = !chosen.isEmpty();
                if (valid && h->m_needs.packs)
                    valid = h->m_needs.packs->list(o.packType).contains(chosen);
                value = (valid ? chosen : o.byDefault).toUtf8();
            } else {
                const bool isOne = std::any_of(o.choices.cbegin(), o.choices.cend(), [&](const Choice& c) { return c.value == chosen; });
                value = (isOne ? chosen : o.byDefault).toLatin1();
            }
            if (out && most) {
                const uint32_t n = std::min(most - 1, uint32_t(value.size()));
                std::memcpy(out, value.constData(), n);
                out[n] = 0;
                sanitizeUtf8Buffer(out, size_t(most));
            }
            return 1;
        }
        return 0;
    }

    static void pace(void* self, OsmDisplay display, uint32_t timesASecond)
    {
        Host* h = of(self);
        QMutexLocker locked(&h->m_lock);
        const auto place = h->m_displays.find(display);
        if (place != h->m_displays.end())
            place->pace = std::min(std::max(timesASecond, 1u), limits::kMostPace);
    }

    // ---- a panel

    static void panelBegin(void* self, OsmDisplay display, uint32_t rgba)
    {
        Host* h = of(self);
        if (!h->may(UsePanels, "osm_panel_begin") || !h->isDrawing(display))
            return;
        h->m_panel = display;
        h->m_steps = draw::Steps();
        h->m_steps.ground = rgba;
    }

    static void panelRect(void* self, float x, float y, float w, float high, float radius, uint32_t rgba)
    {
        const float v[5] = {x, y, w, high, radius};
        of(self)->step("osm_panel_rect", draw::Step::Rect, v, rgba);
    }

    static void panelLine(void* self, float x1, float y1, float x2, float y2, float width, uint32_t rgba)
    {
        const float v[5] = {x1, y1, x2, y2, width};
        of(self)->step("osm_panel_line", draw::Step::Line, v, rgba);
    }

    static void panelShape(void* self, const float* xy, uint32_t points, uint32_t rgba)
    {
        Host* h = of(self);
        if (!h->inPanel("osm_panel_shape") || !xy || points < 3)
            return;
        if (points > limits::kPoints)
            return h->over("a shape has more than 20,000 points");
        if (!isFinite(xy, size_t(points) * 2) || !h->stepFits())
            return;
        draw::Step s;
        s.kind = draw::Step::Shape;
        s.rgba = rgba;
        s.xy = floatsOf(xy, size_t(points) * 2);
        h->m_steps.steps.append(s);
    }

    static void panelText(void* self, float x, float y, float size, uint32_t align, uint32_t rgba, const char* text)
    {
        const float v[5] = {x, y, size, 0, 0};
        of(self)->step("osm_panel_text", draw::Step::Text, v, rgba, align, text);
    }

    static void panelPixels(void* self, uint32_t w, uint32_t high, const uint8_t* rgba)
    {
        Host* h = of(self);
        if (!h->inPanel("osm_panel_pixels") || !rgba || !w || !high)
            return;
        if (w > limits::kPixels || high > limits::kPixels)
            return h->over(kLargePicture);
        if (!h->stepFits())
            return;
        draw::Step s;
        s.kind = draw::Step::Pixels;
        s.picture = QImage(rgba, int(w), int(high), int(w) * 4, QImage::Format_RGBA8888).copy();
        h->m_steps.steps.append(s);
    }

    static void panelEnd(void* self)
    {
        Host* h = of(self);
        if (!h->inPanel("osm_panel_end"))
            return;
        Drawn& d = h->m_drawn[h->m_panel];
        d.steps = std::move(h->m_steps);
        d.panelDrawing++;
        h->m_steps = draw::Steps();
        h->m_panel = 0;
    }

    // ---- a scene

    static void sceneBegin(void* self, OsmDisplay display)
    {
        Host* h = of(self);
        if (!h->may(UseHolograms, "osm_scene_begin") || !h->isDrawing(display))
            return;
        h->m_scene = display;
        h->m_pieces = draw::Scene();
        h->m_points = h->m_indices = 0;
    }

    static void sceneLines(void* self, const float* xyz, uint32_t points, float width, uint32_t rgba) { of(self)->dots("osm_scene_lines", draw::Piece::Lines, xyz, points & ~1u, width, rgba); }
    static void scenePoints(void* self, const float* xyz, uint32_t points, float size, uint32_t rgba) { of(self)->dots("osm_scene_points", draw::Piece::Points, xyz, points, size, rgba); }

    static void sceneMesh(void* self, const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba)
    {
        Host* h = of(self);
        indices -= indices % 3;
        if (!h->inScene("osm_scene_mesh") || !xyz || !triangles || !points || !indices)
            return;
        if (points > limits::kPoints - h->m_points)
            return h->over(kManyPoints);
        if (indices > limits::kIndices - h->m_indices)
            return h->over(kManyIndices);
        if (!isFinite(xyz, size_t(points) * 3))
            return;
        if (std::any_of(triangles, triangles + indices, [points](uint32_t i) { return i >= points; }))
            return h->once(QStringLiteral("osm_scene_mesh: a triangle has a point that isn't there; the mesh is left out"));
        draw::Piece p;
        p.kind = draw::Piece::Mesh;
        p.rgba = rgba;
        p.xyz = floatsOf(xyz, size_t(points) * 3);
        p.triangles = QVector<uint32_t>(int(indices), 0u);
        std::memcpy(p.triangles.data(), triangles, size_t(indices) * sizeof(uint32_t));
        h->m_points += points;
        h->m_indices += indices;
        h->m_pieces.pieces.append(p);
    }

    static void sceneText(void* self, float x, float y, float z, float size, uint32_t align, uint32_t rgba, const char* text)
    {
        Host* h = of(self);
        const float v[4] = {x, y, z, size};
        if (!h->inScene("osm_scene_text") || !isFinite(v, 4) || !text || !text[0] || !h->pointsThatFit(1))
            return;
        draw::Piece p;
        p.kind = draw::Piece::Text;
        p.rgba = rgba;
        p.size = size;
        p.xyz = {x, y, z};
        p.align = align;
        p.text = textOf(text);
        h->m_points++;
        h->m_pieces.pieces.append(p);
    }

    static void scenePanel(void* self, const float* corner, const float* right, const float* up)
    {
        Host* h = of(self);
        if (!h->may(UsePanels, "osm_scene_panel") || !h->inScene("osm_scene_panel") || !corner || !right || !up)
            return;
        const float v[9] = {corner[0], corner[1], corner[2], right[0], right[1], right[2], up[0], up[1], up[2]};
        if (!isFinite(v, 9) || !h->pointsThatFit(1))
            return;
        draw::Piece p;
        p.kind = draw::Piece::Panel;
        p.rgba = 0xffffffff;
        p.xyz = floatsOf(v, 9);
        h->m_points++;
        h->m_pieces.pieces.append(p);
    }

    static void sceneEnd(void* self)
    {
        Host* h = of(self);
        if (!h->inScene("osm_scene_end"))
            return;
        Drawn& d = h->m_drawn[h->m_scene];
        d.scene = std::move(h->m_pieces);
        d.sceneDrawing++;
        h->m_pieces = draw::Scene();
        h->m_scene = 0;
    }

    // ---- API 1.1 trailing calls

    static void shipPace(void* self, OsmShip ship, uint32_t timesASecond)
    {
        Host* h = of(self);
        if (!h->may(UseEffects, "osm_ship_pace") || !ship)
            return;
        QMutexLocker locked(&h->m_lock);
        h->m_shipPaces.insert(ship, std::min(std::max(timesASecond, 1u), limits::kMostPace));
    }

    static OsmSound soundLoad(void* self, const char* packId, const char* file, uint32_t channel)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_load") || !h->m_needs.audio || !file)
            return 0;
        return h->m_needs.audio->load(h->m_mod.id, packId ? textOf(packId) : QString(), textOf(file), channel);
    }

    static uint32_t soundPlay(void* self, OsmSound sound, OsmShip ship, const float* at, float gain, float pitch, uint32_t loop)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_play") || !h->m_needs.audio)
            return 0;
        return h->m_needs.audio->play(h->m_mod.id, sound, ship, at, gain, pitch, loop);
    }

    static void soundStop(void* self, uint32_t voice)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_stop") || !h->m_needs.audio)
            return;
        h->m_needs.audio->stop(h->m_mod.id, voice);
    }

    static void soundSet(void* self, uint32_t voice, float gain, float pitch)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_set") || !h->m_needs.audio)
            return;
        h->m_needs.audio->set(h->m_mod.id, voice, gain, pitch);
    }

    static void soundFree(void* self, OsmSound sound)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_free") || !h->m_needs.audio)
            return;
        h->m_needs.audio->freeSound(h->m_mod.id, sound);
    }

    static void audioMuteStockAlert(void* self, OsmShip ship, uint32_t mask)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_audio_mute_stock_alert") || !h->m_needs.audio || !ship)
            return;
        h->m_needs.audio->muteStockAlert(h->m_mod.id, ship, mask, h->nowSec());
    }

    static void particlesEmit(void* self, OsmShip ship, const OsmParticle* list, uint32_t count)
    {
        Host* h = of(self);
        if (!h->may(UseEffects, "osm_particles_emit") || !h->m_needs.particles || !ship || !list || !count)
            return;
        h->m_needs.particles->emit(ship, list, count);
    }

    static void shipSceneBegin(void* self, OsmShip ship)
    {
        Host* h = of(self);
        if (!h->may(UseEffects, "osm_ship_scene_begin") || h->m_inside != os::currentThreadId() || !ship)
            return;
        h->m_shipScene = ship;
        h->m_shipPieces = draw::Scene();
        h->m_shipPoints = h->m_shipIndices = 0;
    }

    static void shipSceneLines(void* self, const float* xyz, uint32_t points, float width, uint32_t rgba)
    {
        of(self)->shipDots("osm_ship_scene_lines", draw::Piece::Lines, xyz, points & ~1u, width, rgba);
    }

    static void shipScenePoints(void* self, const float* xyz, uint32_t points, float size, uint32_t rgba)
    {
        of(self)->shipDots("osm_ship_scene_points", draw::Piece::Points, xyz, points, size, rgba);
    }

    static void shipSceneMesh(void* self, const float* xyz, uint32_t points, const uint32_t* triangles, uint32_t indices, uint32_t rgba)
    {
        Host* h = of(self);
        indices -= indices % 3;
        if (!h->inShipScene("osm_ship_scene_mesh") || !xyz || !triangles || !points || !indices)
            return;
        if (points > limits::kPoints - h->m_shipPoints)
            return h->over(kManyPoints);
        if (indices > limits::kIndices - h->m_shipIndices)
            return h->over(kManyIndices);
        if (!isFinite(xyz, size_t(points) * 3))
            return;
        if (std::any_of(triangles, triangles + indices, [points](uint32_t i) { return i >= points; }))
            return h->once(QStringLiteral("osm_ship_scene_mesh: a triangle has a point that isn't there; the mesh is left out"));
        draw::Piece p;
        p.kind = draw::Piece::Mesh;
        p.rgba = rgba;
        p.xyz = floatsOf(xyz, size_t(points) * 3);
        p.triangles = QVector<uint32_t>(int(indices), 0u);
        std::memcpy(p.triangles.data(), triangles, size_t(indices) * sizeof(uint32_t));
        h->m_shipPoints += points;
        h->m_shipIndices += indices;
        h->m_shipPieces.pieces.append(p);
    }

    static void shipSceneText(void* self, float x, float y, float z, float size, uint32_t align, uint32_t rgba, const char* text)
    {
        Host* h = of(self);
        const float v[4] = {x, y, z, size};
        if (!h->inShipScene("osm_ship_scene_text") || !isFinite(v, 4) || !text || !text[0] || !h->shipPointsThatFit(1))
            return;
        draw::Piece p;
        p.kind = draw::Piece::Text;
        p.rgba = rgba;
        p.size = size;
        p.xyz = {x, y, z};
        p.align = align;
        p.text = textOf(text);
        h->m_shipPoints++;
        h->m_shipPieces.pieces.append(p);
    }

    static void shipSceneEnd(void* self)
    {
        Host* h = of(self);
        if (!h->inShipScene("osm_ship_scene_end"))
            return;
        h->m_shipScenes.insert(h->m_shipScene, std::move(h->m_shipPieces));
        h->m_shipPieces = draw::Scene();
        h->m_shipScene = 0;
    }

    static void lightSet(void* self, OsmShip ship, uint32_t slot, const OsmLight* light)
    {
        Host* h = of(self);
        if (!h->may(UseLights, "osm_light_set") || !h->m_needs.lights || !ship || !light)
            return;
        h->m_needs.lights->set(h->m_mod.id, ship, slot, light);
    }

    static void lightClear(void* self, OsmShip ship, uint32_t slot)
    {
        Host* h = of(self);
        if (!h->may(UseLights, "osm_light_clear") || !h->m_needs.lights || !ship)
            return;
        h->m_needs.lights->clear(h->m_mod.id, ship, slot);
    }

    static void roomLightScale(void* self, OsmShip ship, const char* roomName, float r, float g, float b)
    {
        Host* h = of(self);
        if (!h->may(UseLights, "osm_room_light_scale") || !h->m_needs.lights || !ship)
            return;
        h->m_needs.lights->roomScale(h->m_mod.id, ship, textOf(roomName), r, g, b, h->nowSec());
    }

    static uint32_t partsTagged(void* self, OsmShip ship, const char* prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_parts_tagged") || !h->m_needs.parts || !ship)
            return 0;
        const uint32_t count = h->m_needs.parts->tagged(ship, textOf(prefix), out, stride, most);
        constexpr size_t kGroupOffset = offsetof(OsmTaggedPart, group);
        if (out && stride > kGroupOffset) {
            const size_t groupCap = std::min<size_t>(sizeof(OsmTaggedPart::group), size_t(stride) - kGroupOffset);
            const uint32_t copied = std::min(count, most);
            for (uint32_t i = 0; i < copied; ++i) {
                char* grp = reinterpret_cast<char*>(out) + size_t(i) * stride + kGroupOffset;
                sanitizeUtf8Buffer(grp, groupCap);
            }
        }
        return count;
    }

    static void partHide(void* self, OsmShip ship, uint16_t partId, uint32_t hidden)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_part_hide") || !h->m_needs.parts || !ship)
            return;
        h->m_needs.parts->hide(h->m_mod.id, ship, partId, hidden != 0);
    }

    static OsmMesh partMeshOf(void* self, OsmShip ship, uint16_t partId)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_part_mesh_of") || !h->m_needs.parts || !ship)
            return 0;
        return h->m_needs.parts->meshOf(h->m_mod.id, ship, partId);
    }

    static OsmMesh meshCreate(void* self, const OsmMeshDesc* desc)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_mesh_create") || !h->m_needs.parts || !desc)
            return 0;
        return h->m_needs.parts->meshCreate(h->m_mod.id, desc);
    }

    static void meshFree(void* self, OsmMesh mesh)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_mesh_free") || !h->m_needs.parts || !mesh)
            return;
        h->m_needs.parts->meshFree(h->m_mod.id, mesh);
    }

    static void drawMesh(void* self, OsmShip ship, OsmMesh mesh, const float* mat4, uint32_t tintRgba, float emissive)
    {
        Host* h = of(self);
        if (!h->may(UseParts, "osm_draw_mesh") || !h->m_needs.parts || !ship || !mesh || !mat4)
            return;
        h->m_needs.parts->drawMesh(h->m_mod.id, ship, mesh, mat4, tintRgba, emissive);
    }

    static uint32_t packList(void* self, const char* packType, char* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        if (!h->may(UsePacks, "osm_pack_list") || !h->m_needs.packs)
            return 0;
        const QStringList ids = h->m_needs.packs->list(textOf(packType));
        const uint32_t count = uint32_t(ids.size());
        if (out && stride) {
            const uint32_t copyN = std::min(count, most);
            for (uint32_t i = 0; i < copyN; ++i) {
                const QByteArray utf8 = ids[int(i)].toUtf8();
                char* dst = out + size_t(i) * stride;
                const size_t n = std::min<size_t>(size_t(stride - 1), size_t(utf8.size()));
                std::memcpy(dst, utf8.constData(), n);
                dst[n] = '\0';
                sanitizeUtf8Buffer(dst, size_t(stride));
            }
        }
        return count;
    }

    static uint32_t packFile(void* self, const char* packId, const char* file, uint8_t* out, uint32_t most)
    {
        Host* h = of(self);
        if (!h->may(UsePacks, "osm_pack_file") || !h->m_needs.packs || !file)
            return 0;
        const QByteArray data = h->m_needs.packs->readFileForMod(h->m_mod.id, packId ? textOf(packId) : QString(), textOf(file), most);
        if (data.isEmpty())
            return 0;
        if (out && most) {
            const uint32_t n = std::min(uint32_t(data.size()), most);
            std::memcpy(out, data.constData(), n);
        }
        return uint32_t(data.size());
    }

    static uint32_t imageDecode(void* /*self*/, const uint8_t* data, uint32_t len, uint32_t* outW, uint32_t* outH, uint8_t* outRgba, uint32_t maxBytes)
    {
        if (outW)
            *outW = 0;
        if (outH)
            *outH = 0;
        if (!data || len < 24 || len > kMaxPngInputBytes || len > uint32_t(std::numeric_limits<int>::max()) || !outW || !outH)
            return 0;
        // Validate PNG signature and IHDR dimensions before allocating/decoding to block decompression bombs.
        static const uint8_t kPngSig[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
        if (std::memcmp(data, kPngSig, 8) != 0)
            return 0;
        const uint32_t ihdrLen = readBe32(data + 8);
        if (ihdrLen != 13 || std::memcmp(data + 12, "IHDR", 4) != 0)
            return 0;
        const uint32_t ihdrW = readBe32(data + 16);
        const uint32_t ihdrH = readBe32(data + 20);
        if (ihdrW == 0 || ihdrH == 0 || ihdrW > kMaxDecodedDim || ihdrH > kMaxDecodedDim)
            return 0;
        const uint64_t expectedBytes = uint64_t(ihdrW) * uint64_t(ihdrH) * 4ull;
        if (expectedBytes > kMaxDecodedBytes)
            return 0;
        if (outRgba != nullptr && expectedBytes > uint64_t(maxBytes))
            return 0;

        const QImage img = QImage::fromData(data, int(len), "PNG");
        if (img.isNull() || img.width() <= 0 || img.height() <= 0)
            return 0;
        const uint32_t w = uint32_t(img.width());
        const uint32_t h = uint32_t(img.height());
        if (w > kMaxDecodedDim || h > kMaxDecodedDim || w != ihdrW || h != ihdrH)
            return 0;
        const uint64_t bytes = uint64_t(w) * uint64_t(h) * 4ull;
        if (bytes > kMaxDecodedBytes)
            return 0;
        if (outRgba != nullptr) {
            if (bytes > uint64_t(maxBytes))
                return 0;
            const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
            if (rgba.isNull() || uint32_t(rgba.width()) != w || uint32_t(rgba.height()) != h)
                return 0;
            const size_t rowBytes = size_t(w) * 4u;
            for (uint32_t y = 0; y < h; ++y)
                std::memcpy(outRgba + size_t(y) * rowBytes, rgba.constScanLine(int(y)), rowBytes);
        }
        *outW = w;
        *outH = h;
        return 1;
    }

    // ---- API 1.2 trailing calls

    static uint32_t rooms(void* self, OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseShip, "osm_rooms") && h->m_needs.ships ? h->m_needs.ships->rooms(ship, out, stride, most) : 0;
    }

    static uint32_t repairNeeds(void* self, OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseShip, "osm_repair_needs") && h->m_needs.ships ? h->m_needs.ships->repairNeeds(ship, out, stride, most) : 0;
    }

    static uint32_t shots(void* self, OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseCombat, "osm_shots") && h->m_needs.ships ? h->m_needs.ships->shots(ship, out, stride, most) : 0;
    }

    static uint32_t weapons(void* self, OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseCombat, "osm_weapons") && h->m_needs.ships ? h->m_needs.ships->weapons(ship, out, stride, most) : 0;
    }

    static int where(void* self, OsmWhere* out)
    {
        Host* h = of(self);
        if (!out || out->size < sizeof(uint32_t))
            return 0;
        const uint32_t copySize = std::min(out->size, uint32_t(sizeof(OsmWhere)));
        OsmWhere w = {};
        const bool ok = h->m_needs.ships && h->m_needs.ships->where(&w);
        if (!ok)
            w = {};
        w.size = copySize;
        std::memcpy(out, &w, copySize);
        return ok ? 1 : 0;
    }

    static uint32_t mapVersion(void* self)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_version") && h->m_needs.starmap ? h->m_needs.starmap->version() : 0;
    }

    static uint32_t mapStars(void* self, OsmMapStar* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_stars") && h->m_needs.starmap ? h->m_needs.starmap->stars(out, stride, most) : 0;
    }

    static uint32_t mapLanes(void* self, OsmMapLane* out, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_lanes") && h->m_needs.starmap ? h->m_needs.starmap->lanes(out, stride, most) : 0;
    }

    static uint32_t mapRoute(void* self, OsmShip ship, uint32_t* starIds, uint32_t most)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_route") && h->m_needs.starmap ? h->m_needs.starmap->route(ship, starIds, most) : 0;
    }

    static int mapHere(void* self, OsmShip ship, float at[3], uint32_t* selectedStar)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_here") && h->m_needs.starmap && h->m_needs.starmap->here(ship, at, selectedStar) ? 1 : 0;
    }

    static int mapGalaxy(void* self, uint32_t* w, uint32_t* hPx, float* radiusPc, float* corePc, uint8_t* rgba, uint32_t maxBytes)
    {
        Host* h = of(self);
        return h->may(UseStarmap, "osm_map_galaxy") && h->m_needs.starmap && h->m_needs.starmap->galaxy(w, hPx, radiusPc, corePc, rgba, maxBytes) ? 1 : 0;
    }

    static uint32_t files(void* self, const char* option, char* names, uint32_t stride, uint32_t most)
    {
        Host* h = of(self);
        if (!h->may(UseFiles, "osm_files"))
            return 0;
        const QString folder = h->folderOptionPath(option);
        if (folder.isEmpty())
            return 0;
        QStringList listed;
        if (!FolderSandbox::listFiles(folder, &listed))
            return 0;
        const uint32_t count = uint32_t(listed.size());
        if (names && stride > 0) {
            const uint32_t copyN = std::min(count, most);
            for (uint32_t i = 0; i < copyN; ++i) {
                char* dst = names + size_t(i) * stride;
                const QByteArray utf8 = listed[int(i)].toUtf8();
                const size_t n = std::min<size_t>(size_t(stride - 1), size_t(utf8.size()));
                std::memcpy(dst, utf8.constData(), n);
                dst[n] = '\0';
                sanitizeUtf8Buffer(dst, size_t(stride));
            }
        }
        return count;
    }

    static uint32_t fileRead(void* self, const char* option, const char* name, uint32_t offset, uint8_t* out, uint32_t most)
    {
        Host* h = of(self);
        if (!h->may(UseFiles, "osm_file_read") || !name || !out || !most)
            return 0;
        const QString folder = h->folderOptionPath(option);
        if (folder.isEmpty())
            return 0;
        QByteArray data;
        if (!FolderSandbox::readFile(folder, textOf(name), offset, &data, most))
            return 0;
        if (data.isEmpty())
            return 0;
        const uint32_t n = std::min(uint32_t(data.size()), most);
        std::memcpy(out, data.constData(), n);
        return n;
    }

    static int musicPlay(void* self, const char* option, const char* name, float gain, float fadeS, uint32_t loop)
    {
        Host* h = of(self);
        if (!h->may(UseMusic, "osm_music_play") || !h->m_needs.music || !name)
            return 0;
        const QString folder = h->folderOptionPath(option);
        if (folder.isEmpty())
            return 0;
        return h->m_needs.music->play(folder, textOf(name), gain, fadeS, loop != 0) ? 1 : 0;
    }

    static void musicStop(void* self, float fadeS)
    {
        Host* h = of(self);
        if (!h->may(UseMusic, "osm_music_stop") || !h->m_needs.music)
            return;
        h->m_needs.music->stop(fadeS);
    }

    static int panelView(void* self, OsmDisplay display, uint32_t px)
    {
        Host* h = of(self);
        if (!h->may(UseView, "osm_panel_view") || !h->m_needs.viewscreen)
            return 0;
        Place place;
        {
            QMutexLocker locked(&h->m_lock);
            const auto it = h->m_displays.constFind(display);
            if (it == h->m_displays.constEnd())
                return 0;
            place = it.value();
        }
        if (place.building != 0 || place.ship == 0)
            return 0;
        return h->m_needs.viewscreen->request(display, place.ship, place.at, place.fwd, px) ? 1 : 0;
    }

    static int shipAboard(void* self, OsmShip ship)
    {
        Host* h = of(self);
        return h->m_needs.ships && h->m_needs.ships->shipAboard(ship) ? 1 : 0;
    }

    static int soundPlaying(void* self, uint32_t voice)
    {
        Host* h = of(self);
        if (!h->may(UseAudio, "osm_sound_playing") || !h->m_needs.audio)
            return 0;
        return h->m_needs.audio->isPlaying(voice) ? 1 : 0;
    }

    // ---- mixins

    static int mixin(void* self, const char* function, void* mine, void** next)
    {
        Host* h = of(self);
        return h->may(UseMixins, "osm_mixin") && h->m_needs.mixins && function && h->m_needs.mixins->add(h->m_mod.id, QByteArray(function), mine, next);
    }

    static int patch(void* self, uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size)
    {
        Host* h = of(self);
        if (!h->may(UseMixins, "osm_patch") || !h->m_needs.mixins || !expect || !bytes || !size || size > 0x10000)
            return 0;
        return h->m_needs.mixins->patch(h->m_mod.id, at, QByteArray(reinterpret_cast<const char*>(expect), int(size)), QByteArray(reinterpret_cast<const char*>(bytes), int(size)));
    }

    static OsmShip shipOf(void* self, const void* ship)
    {
        Host* h = of(self);
        return h->m_needs.ships ? h->m_needs.ships->handle(static_cast<const DaSc*>(ship)) : 0;
    }
};

Host::Host(const Manifest& mod, Needs needs) : m_mod(mod), m_needs(std::move(needs))
{
    m_table = {
        sizeof(OsmHost), OSM_API_VERSION, this,
        Calls::log, Calls::aboard, Calls::viewer, Calls::shipState, Calls::systems, Calls::stations, Calls::contacts, Calls::contactsSource,
        Calls::shipTriangles, Calls::option, Calls::pace,
        Calls::panelBegin, Calls::panelRect, Calls::panelLine, Calls::panelShape, Calls::panelText, Calls::panelPixels, Calls::panelEnd,
        Calls::sceneBegin, Calls::sceneLines, Calls::scenePoints, Calls::sceneMesh, Calls::sceneText, Calls::scenePanel, Calls::sceneEnd,
        // API 1.1 trailing 25 slots
        Calls::shipPace,
        Calls::soundLoad, Calls::soundPlay, Calls::soundStop, Calls::soundSet, Calls::soundFree, Calls::audioMuteStockAlert,
        Calls::particlesEmit,
        Calls::shipSceneBegin, Calls::shipSceneLines, Calls::shipScenePoints, Calls::shipSceneMesh, Calls::shipSceneText, Calls::shipSceneEnd,
        Calls::lightSet, Calls::lightClear, Calls::roomLightScale,
        Calls::partsTagged, Calls::partHide, Calls::partMeshOf, Calls::meshCreate, Calls::meshFree, Calls::drawMesh,
        Calls::packList, Calls::packFile, Calls::imageDecode,
        // API 1.2 trailing 18 slots
        Calls::rooms, Calls::repairNeeds, Calls::shots, Calls::weapons, Calls::where,
        Calls::mapVersion, Calls::mapStars, Calls::mapLanes, Calls::mapRoute, Calls::mapHere, Calls::mapGalaxy,
        Calls::files, Calls::fileRead, Calls::musicPlay, Calls::musicStop, Calls::panelView, Calls::shipAboard, Calls::soundPlaying,
    };
    m_native = {sizeof(OsmNative), OSM_API_VERSION, this, Calls::mixin, Calls::patch, Calls::shipOf};
}

void Host::opened(OsmDisplay display, OsmShip ship, OsmBuilding building, const float at[3], const float fwd[3])
{
    QMutexLocker locked(&m_lock);
    Place place;
    place.ship = ship;
    place.building = building;
    place.pace = limits::kPace;
    if (at)
        std::copy_n(at, 3, place.at);
    if (fwd)
        std::copy_n(fwd, 3, place.fwd);
    m_displays.insert(display, place);
}

void Host::setOptions(const QHash<QString, QString>& options)
{
    QMutexLocker locked(&m_lock);
    m_needs.options = options;
}

QString Host::folderOptionPath(const char* optionId) const
{
    const QString wanted = textOf(optionId);
    if (wanted.isEmpty())
        return QString();
    for (const Option& o : m_mod.options) {
        if (o.id == wanted && o.type == QLatin1String("folder")) {
            QMutexLocker locked(&m_lock);
            return m_needs.options.value(o.id).trimmed();
        }
    }
    return QString();
}

void Host::closed(OsmDisplay display)
{
    m_drawn.remove(display);
    QMutexLocker locked(&m_lock);
    m_displays.remove(display);
}

void Host::seenFrom(OsmDisplay display, const float eye[3])
{
    QMutexLocker locked(&m_lock);
    const auto place = m_displays.find(display);
    if (place == m_displays.end())
        return;
    place->isSeen = eye != nullptr;
    for (int i = 0; i < 3; ++i)
        place->eye[i] = eye ? eye[i] : 0;
}

void Host::enter()
{
    m_panel = m_scene = 0;
    m_shipScene = 0;
    m_inside = os::currentThreadId();
}

void Host::leave()
{
    m_inside = 0;
    m_panel = m_scene = 0;
    m_shipScene = 0;
    m_steps = draw::Steps();
    m_pieces = draw::Scene();
    m_shipPieces = draw::Scene();
}

const Drawn* Host::drawnOn(OsmDisplay display) const
{
    const auto d = m_drawn.constFind(display);
    return d == m_drawn.constEnd() ? nullptr : &*d;
}

const draw::Scene* Host::shipSceneOf(OsmShip ship) const
{
    const auto it = m_shipScenes.constFind(ship);
    return it == m_shipScenes.constEnd() ? nullptr : &*it;
}

uint32_t Host::paceOf(OsmDisplay display) const
{
    QMutexLocker locked(&m_lock);
    const auto place = m_displays.constFind(display);
    return place == m_displays.constEnd() ? limits::kPace : place->pace;
}

uint32_t Host::shipPaceOf(OsmShip ship) const
{
    QMutexLocker locked(&m_lock);
    return m_shipPaces.value(ship, limits::kPace);
}

bool Host::may(Use use, const char* call)
{
    if (m_mod.uses & use)
        return true;
    {
        QMutexLocker locked(&m_lock);
        const QString key = QStringLiteral("use ") + QLatin1String(nameOf(use));
        if (m_said.contains(key))
            return false;
        m_said.insert(key);
    }
    say(QStringLiteral("%1 does nothing, because \"%2\" isn't in uses in mod.json").arg(QLatin1String(call), QLatin1String(nameOf(use))));
    return false;
}

void Host::over(const char* limit)
{
    once(QLatin1String(limit) + QStringLiteral("; the rest is left out"));
}

void Host::once(const QString& what)
{
    {
        QMutexLocker locked(&m_lock);
        if (m_said.contains(what))
            return;
        m_said.insert(what);
    }
    say(what);
}

void Host::say(const QString& line) const
{
    if (m_needs.log)
        m_needs.log(m_mod.id + QStringLiteral(": ") + line);
}

double Host::nowSec() const
{
    return m_needs.now ? m_needs.now() : 0.0;
}

bool Host::isDrawing(OsmDisplay display) const
{
    if (m_inside != os::currentThreadId())
        return false;
    QMutexLocker locked(&m_lock);
    return m_displays.contains(display);
}

bool Host::inPanel(const char* call)
{
    return may(UsePanels, call) && m_inside == os::currentThreadId() && m_panel;
}

bool Host::inScene(const char* call)
{
    return may(UseHolograms, call) && m_inside == os::currentThreadId() && m_scene;
}

bool Host::inShipScene(const char* call)
{
    return may(UseEffects, call) && m_inside == os::currentThreadId() && m_shipScene;
}

bool Host::stepFits()
{
    if (uint32_t(m_steps.steps.size()) < limits::kSteps)
        return true;
    over(kManySteps);
    return false;
}

uint32_t Host::pointsThatFit(uint32_t points)
{
    const uint32_t left = limits::kPoints - m_points;
    if (points <= left)
        return points;
    over(kManyPoints);
    return left;
}

uint32_t Host::shipPointsThatFit(uint32_t points)
{
    const uint32_t left = limits::kPoints - m_shipPoints;
    if (points <= left)
        return points;
    over(kManyPoints);
    return left;
}

void Host::step(const char* call, draw::Step::Kind kind, const float v[5], uint32_t rgba, uint32_t align, const char* text)
{
    if (!inPanel(call) || !isFinite(v, 5) || (kind == draw::Step::Text && (!text || !text[0])) || !stepFits())
        return;
    draw::Step s;
    s.kind = kind;
    s.rgba = rgba;
    std::copy_n(v, 5, s.v);
    s.align = align;
    s.text = textOf(text);
    m_steps.steps.append(s);
}

void Host::dots(const char* call, draw::Piece::Kind kind, const float* xyz, uint32_t points, float size, uint32_t rgba)
{
    if (!inScene(call) || !xyz || !points || !std::isfinite(size))
        return;
    uint32_t count = pointsThatFit(points);
    if (kind == draw::Piece::Lines)
        count &= ~1u;
    if (!count || !isFinite(xyz, size_t(count) * 3))
        return;
    draw::Piece p;
    p.kind = kind;
    p.rgba = rgba;
    p.size = size;
    p.xyz = floatsOf(xyz, size_t(count) * 3);
    m_points += count;
    m_pieces.pieces.append(p);
}

void Host::shipDots(const char* call, draw::Piece::Kind kind, const float* xyz, uint32_t points, float size, uint32_t rgba)
{
    if (!inShipScene(call) || !xyz || !points || !std::isfinite(size))
        return;
    uint32_t count = shipPointsThatFit(points);
    if (kind == draw::Piece::Lines)
        count &= ~1u;
    if (!count || !isFinite(xyz, size_t(count) * 3))
        return;
    draw::Piece p;
    p.kind = kind;
    p.rgba = rgba;
    p.size = size;
    p.xyz = floatsOf(xyz, size_t(count) * 3);
    m_shipPoints += count;
    m_shipPieces.pieces.append(p);
}

} // namespace mods
