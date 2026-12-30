// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the layout of a packed part.
//
// The hook's tests. They read saved copies of the client as files (CLIENT_COPIES) and never start one: a copy is
// laid out in memory as Windows would, and a few of its functions that need nothing else are called there.
#include "core/binding.h"
#include "core/coexist.h"
#include "core/patterns.h"
#include "core/swap.h"
#include "core/testface.h"
#include "core/testlook.h"
#include "core/testpicture.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <windows.h>

static int g_passed = 0, g_failed = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (cond) {                                                                                \
            ++g_passed;                                                                            \
        } else {                                                                                   \
            ++g_failed;                                                                            \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                   \
        }                                                                                          \
    } while (0)
#define CHECK_SAYS(text, part)                                                                     \
    do {                                                                                           \
        if ((text).contains(QLatin1String(part))) {                                                \
            ++g_passed;                                                                            \
        } else {                                                                                   \
            ++g_failed;                                                                            \
            std::fprintf(stderr, "FAIL %s:%d  \"%s\" doesn't say \"%s\"\n", __FILE__, __LINE__,    \
                         qPrintable(text), part);                                                  \
        }                                                                                          \
    } while (0)

static bool close(double a, double b, double by = 1e-6)
{
    return std::fabs(a - b) <= by;
}

// ---------------------------------------------------------------------------------------- saved clients

static QByteArray savedClient(const char* version)
{
    QFile f(QDir(QString::fromLocal8Bit(qgetenv("CLIENT_COPIES"))).filePath(QStringLiteral("live-OpenShores-%1.exe").arg(QLatin1String(version))));
    CHECK(f.open(QIODevice::ReadOnly));
    return f.readAll();
}

static void missingImport()
{
    std::fprintf(stderr, "FATAL: the client's code called a function the test doesn't have\n");
    std::abort();
}

// Lays the file out in memory: sections, relocations, imports from the libraries that are loaded here. No entry
// point, no constructors. The memory is never freed. Null if it can't be done.
static quint8* laidOut(const QByteArray& f)
{
    const auto at = [&](qint64 o) { return f.constData() + o; };
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(at(0));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(at(dos->e_lfanew));
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memcpy(mem, at(0), nt->OptionalHeader.SizeOfHeaders);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (s[i].SizeOfRawData && s[i].VirtualAddress + s[i].SizeOfRawData <= nt->OptionalHeader.SizeOfImage + 0x1000)
            std::memcpy(mem + s[i].VirtualAddress, at(s[i].PointerToRawData), qMin(s[i].SizeOfRawData, s[i].Misc.VirtualSize));
    const quint64 moved = quint64(reinterpret_cast<quintptr>(mem)) - nt->OptionalHeader.ImageBase;
    const IMAGE_DATA_DIRECTORY rel = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    for (quint32 o = 0; o + 8 <= rel.Size;) {
        const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(mem + rel.VirtualAddress + o);
        if (block->SizeOfBlock < 8)
            break;
        const auto* entry = reinterpret_cast<const quint16*>(block + 1);
        for (quint32 k = 0; k < (block->SizeOfBlock - 8) / 2; ++k)
            if (entry[k] >> 12 == IMAGE_REL_BASED_DIR64) {
                quint64 v;
                std::memcpy(&v, mem + block->VirtualAddress + (entry[k] & 0xfff), 8);
                v += moved;
                std::memcpy(mem + block->VirtualAddress + (entry[k] & 0xfff), &v, 8);
            }
        o += block->SizeOfBlock;
    }
    const IMAGE_DATA_DIRECTORY imp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(mem + imp.VirtualAddress); d->Name; ++d) {
        const char* dll = reinterpret_cast<const char*>(mem + d->Name);
        const HMODULE library = GetModuleHandleA(dll); // only what this program has loaded itself
        auto* slot = reinterpret_cast<quint64*>(mem + d->FirstThunk);
        const auto* name = reinterpret_cast<const quint64*>(mem + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        for (; *name; ++name, ++slot) {
            FARPROC fn = nullptr;
            if (library && !(*name >> 63))
                fn = GetProcAddress(library, reinterpret_cast<const char*>(mem + quint32(*name) + 2));
            *slot = fn ? quint64(reinterpret_cast<quintptr>(fn)) : quint64(reinterpret_cast<quintptr>(&missingImport));
        }
    }
    FlushInstructionCache(GetCurrentProcess(), mem, nt->OptionalHeader.SizeOfImage);
    return mem;
}

// ---------------------------------------------------------------------------------------- packed parts

struct Point
{
    double x, y, z;
};
static Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }

struct Tri
{
    Point p[3];
    float uv[3][2];
};

// A rectangle as the game shows it: two triangles, clockwise from the front, the texture upright.
static QVector<Tri> rectangle(Point corner, Point along, Point up)
{
    const Point tl = corner + up, tr = corner + up + along, br = corner + along;
    return {{{corner, tl, tr}, {{0, 0}, {0, 1}, {1, 1}}}, {{tr, br, corner}, {{1, 1}, {1, 0}, {0, 0}}}};
}

static QVector<Tri> textured(QVector<Tri> tris, std::function<QPointF(float, float)> how)
{
    for (Tri& t : tris)
        for (auto& uv : t.uv) {
            const QPointF p = how(uv[0], uv[1]);
            uv[0] = float(p.x());
            uv[1] = float(p.y());
        }
    return tris;
}

struct Shape
{
    QVector<Tri> tris;
    float opacity = 1;
    int as = 3; // 1 a triangle each, 2 quads of two, 3 one polygon
};

static void writeAttributes(QDataStream& out, float opacity)
{
    // Theme, texture, opacity if not 1, paint, reflectivity, glow, shine, effect: all there are, so that each is skipped.
    out << quint8(0xfb | (opacity != 1 ? 4 : 0)) << quint8(2) << quint8(5);
    if (opacity != 1)
        out << opacity;
    out << QColor(10, 20, 30, 255) << 0.25f << 0.5f << 0.75f << quint8(3);
}

static QByteArray packed(const QString& group, const QVector<Shape>& shapes, quint8 type = 1, quint8 bits = 0, quint8 version = 0x11)
{
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_4_1);
    out << type << quint8(0xf0 | bits) << version << quint32(4711) << QStringLiteral("Somebody") << group;
    quint32 faces = 0;
    for (const Shape& s : shapes)
        faces += s.as == 3 ? 1 : quint32(s.tris.size() / s.as);
    out << faces;
    int corner = 0;
    const auto triangle = [&](const Tri& t) {
        for (int i = 0; i < 3; ++i) {
            out << t.p[i].x << t.p[i].y << t.p[i].z << t.uv[i][0] << t.uv[i][1] << 0. << 0. << 1.;
            // Some corners have an effect's place and strength and a glow, most have nothing.
            if (corner++ % 3 == 1)
                out << quint8(0x16) << 1.f << 2.f << 0.5f << QColor(1, 2, 3);
            else
                out << quint8(0);
        }
    };
    for (const Shape& s : shapes) {
        if (s.as == 3) {
            out << quint8(3);
            writeAttributes(out, s.opacity);
            out << quint32(2); // edges
            for (int i = 0; i < 12; ++i)
                out << double(i);
            out << quint32(s.tris.size());
            for (const Tri& t : s.tris)
                triangle(t);
            continue;
        }
        for (int i = 0; i < s.tris.size(); i += s.as) {
            out << quint8(s.as);
            writeAttributes(out, s.opacity);
            for (int k = 0; k < s.as; ++k)
                triangle(s.tris[i + k]);
        }
    }
    return bytes;
}

// 6 x 3 ft on a wall, seen looking forward; 4 x 4 ft on the floor, seen from above with the bow up.
static QVector<Tri> wall() { return rectangle({-3, 100, 5}, {6, 0, 0}, {0, 0, 3}); }
static QVector<Tri> pad() { return rectangle({-2, 90, 1}, {4, 0, 0}, {0, 4, 0}); }

// ---------------------------------------------------------------------------------------- binding

static void testBinding(const char* version)
{
    const QByteArray exe = savedClient(version);
    quint8* mem = laidOut(exe);
    CHECK(mem != nullptr);
    if (!mem)
        return;
    const quintptr base = reinterpret_cast<quintptr>(mem);

    CoffSymbols syms;
    QString why;
    CHECK(syms.load(exe, &why));
    for (int i = 0; i < kNeededCount; ++i)
        CHECK(syms.rva(kNeeded[i]) != 0);

    Binding b;
    CHECK(b.fn(game::kRenderLast) == 0);
    const bool bound = b.bindImage(exe, base, &why);
    if (!bound)
        std::fprintf(stderr, "%s: %s\n", version, qPrintable(why));
    CHECK(bound);
    if (!bound)
        return;
    CHECK(QString::fromLatin1(b.build()->label).contains(QStringLiteral("OpenShores %1 ").arg(QLatin1String(version))));
    CHECK(b.fn(game::kRenderLast) == base + syms.rva(game::kRenderLast));
    CHECK(b.fn("noSuchName") == 0);

    // The entry of RenderLast in the ship's table, and no other table is touched by it.
    const int slot = b.slotOf(game::kScTable, game::kRenderLast);
    CHECK(slot > 0);
    CHECK(b.table(game::kScTable) == base + syms.rva(game::kScTable) + 16);
    CHECK(reinterpret_cast<const quintptr*>(b.table(game::kScTable))[slot] == b.fn(game::kRenderLast));
    CHECK(b.slotOf(game::kScTable, game::kPartPack) == -1);
    std::printf("%s: DaSc::RenderLast is entry %d of its table\n", version, slot);

    // Each check, with one byte of what it reads changed: nothing is bound, and the reason names the place.
    const auto refuses = [&](const char* function, const char* bytes, int which, const char* says) {
        const quint32 rva = syms.rva(function);
        const QByteArray code(reinterpret_cast<const char*>(mem + rva), int(syms.functionEnd(rva) - rva));
        const int at = code.indexOf(QByteArray::fromHex(bytes));
        CHECK(at >= 0);
        if (at < 0)
            return;
        quint8& byte = mem[rva + quint32(at + which)];
        const quint8 old = byte;
        byte ^= 0x08;
        Binding other;
        QString reason;
        CHECK(!other.bindImage(exe, base, &reason));
        CHECK_SAYS(reason, says);
        CHECK(other.build() == nullptr && other.fn(game::kRenderLast) == 0);
        byte = old;
    };
    refuses(game::kRenderLast, "440fb6a9a11c0000", 4, "m_IsAboard");
    refuses(game::kRenderLast, "440fb6a9a11c0000", 1, "m_IsAboard");
    refuses(game::kRenderLast, "4584ed75", 1, "m_IsAboard");
    refuses(game::kRenderLast, "458b542414448b4124", 4, "m_Id");
    refuses(game::kPartWrite, "488d53204c89e14889f0", 3, "m_Group");
    refuses(game::kPartWrite, "488d53204c89e14889f0", 2, "m_Group");
    refuses(game::kHighestPartId, "0fb7410c", 3, "parts");
    refuses(game::kHighestPartId, "8b4a20", 2, "parts");
    {
        quintptr& entry = reinterpret_cast<quintptr*>(b.table(game::kScTable))[slot];
        const quintptr old = entry;
        entry += 16;
        Binding other;
        QString reason;
        CHECK(!other.bindImage(exe, base, &reason));
        CHECK_SAYS(reason, "RenderLast");
        entry = old;
    }
    {
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(mem + reinterpret_cast<IMAGE_DOS_HEADER*>(mem)->e_lfanew);
        nt->FileHeader.TimeDateStamp ^= 1;
        Binding other;
        QString reason;
        CHECK(!other.bindImage(exe, base, &reason));
        CHECK_SAYS(reason, "in memory");
        nt->FileHeader.TimeDateStamp ^= 1;
    }
    // One byte of the file changed: not a build that is known.
    {
        QByteArray changed = exe;
        changed[changed.size() / 2] = char(changed.at(changed.size() / 2) ^ 1);
        Binding other;
        QString reason;
        CHECK(!other.bindImage(changed, base, &reason));
        CHECK_SAYS(reason, "isn't known");
    }

    // The game's own code on a part: it reads one that was packed here, its group name lies where the hook reads it,
    // and it packs the same bytes again.
    const QString group = QStringLiteral("Bridge #osd1-status");
    const QByteArray bytes = packed(group, {{wall(), 1, 3}, {pad(), 0.5f, 2}});
    using Unpack = void* (*)(const QByteArray&);
    const GameCalls calls = gameCalls(b);
    void* part = reinterpret_cast<Unpack>(b.fn("_ZN8AuScPart6UnpackERK10QByteArray"))(bytes);
    CHECK(part != nullptr);
    if (!part)
        return;
    CHECK(*reinterpret_cast<const QString*>(static_cast<const char*>(part) + calls.at.partGroup) == group);
    const QByteArray again = calls.pack(part);
    CHECK(again.size() == bytes.size());
    CHECK(again == bytes);

    // And its own walk over a list of parts made here: the same hash, the same key.
    QHash<quint16, const void*> list;
    for (int i = 1; i < 500; ++i)
        list.insert(quint16(i * 7), part);
    using Highest = quint16 (*)(const void*);
    CHECK(reinterpret_cast<Highest>(b.fn(game::kHighestPartId))(&list) == 499 * 7);

    // A list of places: an id it has gives that place, another one the identity.
    struct Place
    {
        double m[33];
    };
    QHash<quint32, Place> places;
    Place some;
    for (int i = 0; i < 33; ++i)
        some.m[i] = i;
    places.insert(77, some);
    const quint32 known = 77, unknown = 78;
    CHECK(calls.matrix(&places, &known)[13] == 13.0);
    CHECK(calls.matrix(&places, &known) != calls.identity());
    CHECK(calls.matrix(&places, &unknown) == calls.identity());
}

static void testUnknownBuild()
{
    const QByteArray exe = savedClient("2.0.8.2");
    quint8* mem = laidOut(exe);
    CHECK(mem != nullptr);
    Binding b;
    QString why;
    CHECK(!b.bindImage(exe, reinterpret_cast<quintptr>(mem), &why));
    CHECK_SAYS(why, "a0392ffa28f4863f5476a7869ad98012");
    CHECK_SAYS(why, "2026-12-04");
    CHECK(b.build() == nullptr);
    for (int i = 0; i < kNeededCount; ++i)
        CHECK(b.fn(kNeeded[i]) == 0);
    CHECK(!b.bindImage(QByteArray("no program at all"), reinterpret_cast<quintptr>(mem), &why));
}

static void testSwap()
{
    // A page that can only be read, as the client's tables are.
    auto* table = static_cast<quintptr*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    for (quintptr i = 0; i < 8; ++i)
        table[i] = 0x1000 + i;
    DWORD old = 0;
    VirtualProtect(table, 0x1000, PAGE_READONLY, &old);
    const auto protection = [&] {
        MEMORY_BASIC_INFORMATION m;
        VirtualQuery(table, &m, sizeof m);
        return m.Protect;
    };
    const quintptr t = reinterpret_cast<quintptr>(table);
    QString why;
    CHECK(!swapSlot(t, 3, 0x1004, 0x2000, &why)); // another function is there
    CHECK_SAYS(why, "another function");
    CHECK(table[3] == 0x1003 && protection() == PAGE_READONLY);
    CHECK(!swapSlot(t, -1, 0x1003, 0x2000, &why));
    CHECK(!swapSlot(0, 3, 0x1003, 0x2000, &why));
    CHECK(!swapSlot(t, 3, 0x1003, 0, &why));
    CHECK(swapSlot(t, 3, 0x1003, 0x2000, &why) && why.isEmpty());
    for (quintptr i = 0; i < 8; ++i)
        CHECK(table[i] == (i == 3 ? 0x2000 : 0x1000 + i));
    CHECK(protection() == PAGE_READONLY);
    CHECK(!swapSlot(t, 3, 0x1003, 0x3000, &why)); // twice
    CHECK(swapSlot(t, 3, 0x2000, 0x1003, &why) && table[3] == 0x1003); // and back
}

// ---------------------------------------------------------------------------------------- tags and faces

static void testTags()
{
    const auto found = [](const char* group, const char* kind, bool hologram, const char* text) {
        TestTag tag;
        QString why;
        CHECK(findTestTag(QLatin1String(group), &tag, &why) == TagFound::Good);
        CHECK(tag.kind == QLatin1String(kind) && tag.hologram == hologram && tag.text == QLatin1String(text));
    };
    found("#osd1-status", "status", false, "#osd1-status");
    found("#osd1-sensmap", "sensmap", true, "#osd1-sensmap");
    found("#osd1-sensmap-12h-z150", "sensmap", true, "#osd1-sensmap-12h-z150");
    found("Bridge #osd1-status-3 aft", "status", false, "#osd1-status-3");
    const auto refused = [](const char* group, const char* says) {
        TestTag tag;
        QString why;
        CHECK(findTestTag(QLatin1String(group), &tag, &why) == TagFound::Refused);
        CHECK_SAYS(why, says);
        CHECK(!tag.text.isEmpty());
    };
    refused("#osd2-status", "version 2");
    refused("#osd1-toaster", "toaster");
    refused("#osd-status", "can't be read");
    refused("#osd1-", "can't be read");
    refused("#osm1-stars-chart", "stars");
    for (const char* plain : {"", "Bridge", "Deck #1", "#ospital", "osd1-status"}) {
        TestTag tag;
        QString why;
        CHECK(findTestTag(QLatin1String(plain), &tag, &why) == TagFound::None);
    }
}

static bool is(const double v[3], double x, double y, double z)
{
    return close(v[0], x) && close(v[1], y) && close(v[2], z);
}

static void testFaces()
{
    TestFace f;
    QString why;
    for (int as : {1, 2, 3}) {
        CHECK(readTestFace(packed(QStringLiteral("#osd1-status"), {{wall(), 1, as}}), &f, &why));
        CHECK(is(f.corner, -3, 100, 5) && is(f.right, 1, 0, 0) && is(f.up, 0, 0, 1) && is(f.front, 0, -1, 0));
        CHECK(close(f.width, 6) && close(f.height, 3) && !f.level && f.upFromTexture);
    }
    CHECK(readTestFace(packed(QString(), {{pad(), 1, 3}}), &f, &why));
    CHECK(is(f.corner, -2, 90, 1) && is(f.right, 1, 0, 0) && is(f.up, 0, 1, 0) && is(f.front, 0, 0, 1) && f.level);
    // The other half of a face may be a face of its own.
    CHECK(readTestFace(packed(QString(), {{{pad()[0]}, 1, 1}, {{pad()[1]}, 1, 1}}), &f, &why) && close(f.width, 4));

    // The texture turned by a quarter: up is starboard on this wall, and the picture is 3 wide and 6 high.
    CHECK(readTestFace(packed(QString(), {{textured(wall(), [](float u, float v) { return QPointF(-v, u * 2); }), 1, 3}}), &f, &why));
    CHECK(is(f.up, 1, 0, 0) && is(f.right, 0, 0, -1) && is(f.corner, -3, 100, 8) && close(f.width, 3) && close(f.height, 6));
    // A few degrees off, repeated and mirrored: still along the edge, and never mirrored.
    CHECK(readTestFace(packed(QString(), {{textured(wall(), [](float u, float v) { return QPointF(-9 * u + v * .2f, 7 * v + .3f * u); }), 1, 3}}), &f, &why));
    CHECK(is(f.up, 0, 0, 1) && is(f.right, 1, 0, 0));
    // No direction in the texture: the ship's up, and the bow on a level face.
    const auto none = [](float, float) { return QPointF(.5, .5); };
    CHECK(readTestFace(packed(QString(), {{textured(wall(), none), 1, 3}}), &f, &why) && is(f.up, 0, 0, 1) && !f.upFromTexture);
    CHECK(readTestFace(packed(QString(), {{textured(pad(), none), 1, 3}}), &f, &why) && is(f.up, 0, 1, 0));

    // Level within 2 degrees, and only with the front up.
    const auto tilted = [](double degrees) {
        const double a = degrees * 3.14159265358979 / 180;
        return rectangle({0, 0, 0}, {4, 0, 0}, {0, 4 * std::cos(a), 4 * std::sin(a)});
    };
    CHECK(readTestFace(packed(QString(), {{tilted(1.9), 1, 3}}), &f, &why) && f.level);
    CHECK(readTestFace(packed(QString(), {{tilted(2.1), 1, 3}}), &f, &why) && !f.level);
    CHECK(readTestFace(packed(QString(), {{rectangle({0, 0, 0}, {0, 4, 0}, {4, 0, 0}), 1, 3}}), &f, &why) && !f.level && close(f.front[2], -1));

    const auto refused = [&](const QByteArray& bytes, const char* says) {
        QString reason;
        TestFace other;
        CHECK(!readTestFace(bytes, &other, &reason));
        CHECK_SAYS(reason, says);
    };
    const QString g = QStringLiteral("#osd1-status");
    refused(packed(g, {{rectangle({0, 0, 0}, {4, 0, 0}, {0, 2, 0}) + rectangle({0, 2, 0}, {4, 0, 0}, {0, 2, .5}), 1, 3}}), "flat");
    refused(packed(g, {{pad() + rectangle({2, 90, 1}, {-4, 0, 0}, {0, 4, 0}), 1, 3}}), "two sides");
    refused(packed(g, {{rectangle({0, 0, 0}, {4, 0, 0}, {0, 2, 0}) + rectangle({0, 2, 0}, {2, 0, 0}, {0, 2, 0}), 1, 3}}), "rectangle");
    refused(packed(g, {{{pad()[0]}, 1, 1}}), "rectangle");
    refused(packed(g, {{pad(), 0, 3}}), "nothing to see");
    refused(packed(g, {}), "nothing to see");
    refused(packed(g, {{rectangle({0, 0, 0}, {.01, 0, 0}, {0, 4, 0}), 1, 3}}), "small");
    refused(packed(g, {{pad(), 1, 3}}, 6), "plain piece");
    refused(packed(g, {{pad(), 1, 3}}, 1, 4), "left out");
    refused(packed(g, {{pad(), 1, 3}}, 1, 0, 0x12), "version");
    refused(packed(g, {{pad(), 1, 3}}) + '\0', "can't be read");
    refused(packed(g, {{rectangle({1e300, 0, 0}, {4, 0, 0}, {0, 4, 0}), 1, 3}}), "can't be read");
    refused(packed(g, {{rectangle({NAN, 0, 0}, {4, 0, 0}, {0, 4, 0}), 1, 3}}), "can't be read");
    QVector<Tri> many;
    for (int i = 0; i < 2001; ++i)
        many << pad()[0];
    refused(packed(g, {{many, 1, 3}}), "too many");

    // Cut short anywhere, it is refused; with bytes changed at random it is refused or read, and nothing breaks.
    const QByteArray good = packed(g, {{wall(), 1, 3}, {{pad()[0]}, 1, 1}, {pad(), .5f, 2}});
    for (int n = 0; n < good.size(); ++n) {
        QString reason;
        TestFace other;
        CHECK(!readTestFace(good.left(n), &other, &reason) && !reason.isEmpty());
    }
    std::mt19937 rng(20261228);
    const QByteArray one = packed(g, {{wall(), 1, 3}});
    int read = 0;
    for (int i = 0; i < 20000; ++i) {
        QByteArray bent = one;
        for (int k = 0; k < 1 + i % 4; ++k)
            bent[int(rng() % quint32(bent.size()))] = char(rng());
        QString reason;
        TestFace other;
        if (readTestFace(bent, &other, &reason)) {
            ++read;
            if (!(other.width > 0 && other.width < 1e7 && other.height > 0 && other.height < 1e7))
                CHECK(!"a face with a size that isn't one");
        }
    }
    CHECK(read > 0 && read < 20000);
}

// ---------------------------------------------------------------------------------------- the ship

// A game with one ship, as away as TestLook asks for it.
namespace fake {

struct Part
{
    char before[0x20];
    QString group;
    QByteArray bytes;
};

struct Ship
{
    alignas(8) quint8 bytes[0x2000] = {};
};

QHash<quint16, const void*> parts;
bool hasDesign = true, throws = false;
int locks = 0, unlocks = 0, packs = 0, partCalls = 0;
quint32 design = 9;
float cloakAmount = 0, cloakMode = 0;
bool cloaked = false;
double identity[33] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
double place[33] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 10, 20, 30, 1}; // a quarter turn and a step
const double* placeNow = place;

const void* lockDesign(const void*) { ++locks; return hasDesign ? &parts : nullptr; }
void unlockDesign(const void*) { ++unlocks; }
quint32 designId(const void*) { return design; }
const void* partsOf(const void* d) { ++partCalls; return d; }
QByteArray pack(const void* p)
{
    ++packs;
    if (throws)
        throw std::bad_alloc();
    return static_cast<const Part*>(p)->bytes;
}
const double* matrix(const void*, const void* id) { return *static_cast<const quint32*>(id) == 123 ? placeNow : identity; }
const double* identityMatrix() { return identity; }
bool cloakLook(const void*, float* amount, float* mode)
{
    *amount = cloakAmount;
    *mode = cloakMode;
    return cloaked;
}

GameCalls calls()
{
    GameCalls c;
    c.lockDesign = lockDesign;
    c.unlockDesign = unlockDesign;
    c.designId = designId;
    c.parts = partsOf;
    c.pack = pack;
    c.matrix = matrix;
    c.identity = identityMatrix;
    c.cloakLook = cloakLook;
    c.at = {};
    c.at.atomId = 0x14;
    c.at.scIsAboard = 0x1ca1;
    c.at.partGroup = 0x20;
    return c;
}

void set(Ship& s, quint32 id, quint8 aboard)
{
    std::memcpy(s.bytes + 0x14, &id, 4);
    s.bytes[0x1ca1] = aboard;
}

void add(quint16 id, const QString& group, const QByteArray& bytes)
{
    auto* p = new Part;
    p->group = group;
    p->bytes = bytes;
    parts.insert(id, p);
}

// What RenderLast got, to see that it was passed on.
QVector<quintptr> got;
QStringList order;
void renderLast(void* ship, const double* projection, void* info, void* matrices, const void* sceneAtom, void* a, void* b,
                void* c, void* d, void* e, void* f)
{
    got = {quintptr(ship), quintptr(projection), quintptr(info), quintptr(matrices), quintptr(sceneAtom), quintptr(a),
           quintptr(b), quintptr(c), quintptr(d), quintptr(e), quintptr(f)};
    order << QStringLiteral("game");
}

} // namespace fake

static void testShip()
{
    const double projection[33] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const QString status = QStringLiteral("#osd1-status"), radar = QStringLiteral("#osd1-sensmap");
    fake::add(7, status, packed(status, {{wall(), 1, 3}}));
    fake::add(8, radar, packed(radar, {{pad(), 1, 2}}));
    fake::add(9, radar, packed(radar, {{wall(), 1, 3}}));
    fake::add(10, QStringLiteral("#osd1-toaster"), packed(QString(), {{wall(), 1, 3}}));
    fake::add(11, status, packed(status, {{{pad()[0]}, 1, 1}}));
    for (int i = 100; i < 20000; ++i)
        fake::add(quint16(i), i % 2 ? QStringLiteral("Corridor %1").arg(i % 40) : QString(), QByteArray("never asked for"));

    QStringList log;
    qint64 now = 5;
    int paints = 0, off = 0;
    bool fails = false;
    double matrix[16] = {};
    QVector<TestFace> painted;
    const auto paint = [&](const double m[16], const QVector<TestFace>& faces, TestLook::Drawn* drawn, QString* why) {
        ++paints;
        now += 2000000; // 2 ms
        std::memcpy(matrix, m, sizeof matrix);
        painted = faces;
        drawn->setUp = paints == 1;
        *why = QStringLiteral("graphics error 0x502");
        fake::order << QStringLiteral("ours");
        return !fails;
    };
    const auto make = [&] {
        auto look = std::make_unique<TestLook>(fake::calls(), paint, [&](const QString& l) { log << l; }, [&] { return now; });
        look->whenOff = [&] { ++off; };
        return look;
    };
    auto look = make();
    static fake::Ship ship;
    fake::set(ship, 123, 1);

    // The first time: one walk, the tagged parts packed and no other, one line.
    look->ship(ship.bytes, projection, nullptr);
    CHECK(fake::locks == 1 && fake::unlocks == 1 && fake::packs == 4 && paints == 1);
    CHECK(painted.size() == 2 && painted[0].part == 7 && painted[1].part == 8 && painted[1].level);
    CHECK(log.size() == 2);
    const QString line = log.value(0);
    std::printf("%s\n", qPrintable(line));
    for (const char* says : {"ship 123: 19905 parts, aboard", "#osd1-status on part 7 (6.00 x 3.00 ft)", "#osd1-sensmap on part 8 (4.00 x 4.00 ft, level)",
                             "part 9 (sensmap needs a level face", "part 10 (the kind \"toaster\"", "part 11 (it isn't a rectangle", "walking the parts took"})
        CHECK_SAYS(line, says);
    // projection * place, in column order.
    CHECK(close(matrix[1], 2) && close(matrix[4], -2) && close(matrix[12], 20) && close(matrix[13], 40) && close(matrix[14], 30) && close(matrix[15], 1));

    // Then nothing is asked for again but, every two seconds, the number of parts.
    for (int i = 0; i < 700; ++i) {
        now += 14000000; // and the 2 ms make 62.5 frames a second
        look->ship(ship.bytes, projection, nullptr);
    }
    CHECK(paints == 701 && fake::packs == 4 && fake::locks == 1 + 5 && fake::unlocks == fake::locks);
    CHECK(log.size() == 3);
    std::printf("%s\n", qPrintable(log.value(2)));
    for (const char* says : {"drew 2 faces (ship 123 aboard)", "62.", "mean 2.00 ms, worst 2.00 ms"})
        CHECK_SAYS(log.value(2), says);

    // Another ship of the same design: no second walk. It has no place in this picture, so nothing is drawn.
    static fake::Ship sister;
    fake::set(sister, 124, 0);
    look->ship(sister.bytes, projection, nullptr);
    CHECK(fake::packs == 4 && paints == 701);
    CHECK_SAYS(log.last(), "ship 124: 19905 parts, not aboard");
    CHECK_SAYS(log.last(), "design read before");

    // Another design with as many parts is read; so is one that has a part more after two seconds.
    fake::design = 10;
    look->ship(ship.bytes, projection, nullptr);
    CHECK(fake::packs == 8);
    fake::add(12, status, packed(status, {{wall(), 1, 3}}));
    look->ship(ship.bytes, projection, nullptr);
    CHECK(fake::packs == 8 && painted.size() == 2);
    now += 2100000000;
    look->ship(ship.bytes, projection, nullptr);
    CHECK(fake::packs == 13 && painted.size() == 3);

    // The design goes, and comes back: nothing is drawn meanwhile, and the lock is always given back.
    fake::design = 11;
    fake::hasDesign = false;
    int before = paints;
    look->ship(ship.bytes, projection, nullptr);
    look->ship(ship.bytes, projection, nullptr);
    CHECK(paints == before && fake::locks == fake::unlocks);
    fake::hasDesign = true;
    now += 300000000;
    look->ship(ship.bytes, projection, nullptr);
    CHECK(paints == before + 1 && !look->off());

    // Cloaked, seen from outside: neither drawn nor in the log. Aboard: as ever.
    static fake::Ship hidden;
    fake::set(hidden, 125, 0);
    fake::cloaked = true;
    fake::cloakAmount = 1;
    const int lines = log.size();
    look->ship(hidden.bytes, projection, nullptr);
    fake::set(ship, 123, 0);
    before = paints;
    look->ship(ship.bytes, projection, nullptr);
    CHECK(log.size() == lines && paints == before);
    fake::cloakMode = 2; // its own crew's look
    look->ship(ship.bytes, projection, nullptr);
    CHECK(paints == before + 1);
    fake::cloakMode = 0;
    fake::set(ship, 123, 1);
    look->ship(ship.bytes, projection, nullptr);
    CHECK(paints == before + 2);
    fake::cloaked = false;

    // At most 32 faces a ship.
    for (int i = 0; i < 40; ++i)
        fake::add(quint16(30000 + i), status, packed(status, {{wall(), 1, 3}}));
    now += 2100000000;
    look->ship(ship.bytes, projection, nullptr);
    CHECK(painted.size() == 32);
    CHECK_SAYS(log.last(), "at most 32");

    // What isn't as expected turns it off for good, once, with the reason.
    const auto turnsOff = [&](const std::function<void()>& change, const std::function<void()>& back, const char* says) {
        auto fresh = make();
        off = 0;
        change();
        fresh->ship(ship.bytes, projection, nullptr);
        CHECK(fresh->off() && off == 1);
        CHECK_SAYS(log.last(), says);
        CHECK(fake::locks == fake::unlocks);
        back();
        const int soFar = paints, said = log.size();
        fresh->ship(ship.bytes, projection, nullptr);
        CHECK(paints == soFar && off == 1 && log.size() == said);
    };
    turnsOff([&] { fails = true; }, [&] { fails = false; }, "graphics error 0x502");
    turnsOff([&] { fake::throws = true; }, [&] { fake::throws = false; }, "error was thrown");
    turnsOff([&] { fake::set(ship, 123, 7); }, [&] { fake::set(ship, 123, 1); }, "m_IsAboard");
    static double bad[33];
    std::memcpy(bad, fake::place, sizeof bad);
    bad[3] = 1;
    turnsOff([&] { fake::placeNow = bad; }, [&] { fake::placeNow = fake::place; }, "place");

    // In the table: the game's own is called first, with everything it was given, and stays after a failure.
    auto hooked = make();
    quintptr table[3] = {1, reinterpret_cast<quintptr>(&fake::renderLast), 3};
    const quintptr at = reinterpret_cast<quintptr>(table), ours = reinterpret_cast<quintptr>(&RenderLastHook::call);
    QString why;
    RenderLastHook::game = &fake::renderLast;
    RenderLastHook::look = hooked.get();
    hooked->whenOff = [&] { CHECK(swapSlot(at, 1, ours, reinterpret_cast<quintptr>(&fake::renderLast), &why)); };
    CHECK(swapSlot(at, 1, reinterpret_cast<quintptr>(&fake::renderLast), ours, &why));
    const auto call = [&] {
        fake::got.clear();
        fake::order.clear();
        const auto p = [](int i) { return reinterpret_cast<void*>(quintptr(i)); };
        reinterpret_cast<RenderLastHook::Function>(table[1])(ship.bytes, projection, p(3), p(4), p(5), p(6), p(7), p(8), p(9), p(10), p(11));
        CHECK(fake::got == QVector<quintptr>({quintptr(ship.bytes), quintptr(projection), 3, 4, 5, 6, 7, 8, 9, 10, 11}));
    };
    call();
    CHECK(fake::order == QStringList({QStringLiteral("game"), QStringLiteral("ours")}));
    RenderLastHook::first = true;
    call();
    CHECK(fake::order == QStringList({QStringLiteral("ours"), QStringLiteral("game")}));
    RenderLastHook::first = false;
    fails = true;
    call();
    CHECK(table[1] == reinterpret_cast<quintptr>(&fake::renderLast) && hooked->off());
    call();
    CHECK(fake::order == QStringList({QStringLiteral("game")}));
    RenderLastHook::look = nullptr; // the hook has gone, and somebody still has its function
    RenderLastHook::call(ship.bytes, projection, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK(fake::order == QStringList({QStringLiteral("game"), QStringLiteral("game")}));

    // What the walk over these 20,000 parts costs in truth.
    QElapsedTimer clock;
    clock.start();
    TestLook timed(fake::calls(), paint, [](const QString& l) { std::printf("%s\n", qPrintable(l.mid(l.lastIndexOf(QLatin1String("walking"))))); },
                   [&] { return clock.nsecsElapsed(); });
    fails = false;
    timed.ship(ship.bytes, projection, nullptr);
}

// ---------------------------------------------------------------------------------------- pictures

static const QColor kFrame(255, 176, 0), kGreen(64, 224, 96), kWhite(255, 255, 255), kOrange(255, 110, 0), kBlue(79, 199, 255);

static bool like(const QColor& a, const QColor& b, int by = 40)
{
    return std::abs(a.red() - b.red()) <= by && std::abs(a.green() - b.green()) <= by && std::abs(a.blue() - b.blue()) <= by;
}

static int countOf(const QImage& image, const QRect& where, const QColor& color)
{
    int n = 0;
    for (int y = where.top(); y <= where.bottom(); ++y)
        for (int x = where.left(); x <= where.right(); ++x)
            n += like(image.pixelColor(x, y), color);
    return n;
}

static QString pictures()
{
    return QString::fromLocal8Bit(qgetenv("TEST_PICTURES"));
}

static void testPictureItself()
{
    CHECK(testPictureSize(6, 3) == QSize(1024, 512) && testPictureSize(3, 6) == QSize(512, 1024));
    CHECK(testPictureSize(1000, .1) == QSize(1024, 32) && testPictureSize(NAN, 1) == QSize(32, 32));
    for (const QSize& size : {QSize(1024, 512), QSize(512, 1024), QSize(1024, 1024), QSize(1024, 32)}) {
        const QImage p = testPicture(size);
        CHECK(p.size() == size);
        const int w = size.width(), h = size.height();
        // The frame to the last pixel on all four sides.
        CHECK(countOf(p, QRect(0, 0, w, 1), kFrame) == w && countOf(p, QRect(0, h - 1, w, 1), kFrame) == w);
        CHECK(countOf(p, QRect(0, 0, 1, h), kFrame) == h && countOf(p, QRect(w - 1, 0, 1, h), kFrame) == h);
        CHECK(countOf(p, QRect(0, 0, w, h), kWhite) > w * h / 400); // the word
        if (h >= 512)
            p.save(QDir(pictures()).filePath(QStringLiteral("picture-%1x%2.png").arg(w).arg(h)));
    }
    // The arrow points up: its head is the wide part.
    const QImage p = testPicture(QSize(1024, 512));
    const auto widest = [&](int from, int to) {
        int most = 0;
        for (int y = from; y < to; ++y)
            most = qMax(most, countOf(p, QRect(0, y, 330, 1), kGreen));
        return most;
    };
    CHECK(widest(60, 256) > 2 * widest(300, 440));
}

// Every state that is worth asking for, to compare before and after.
static QVector<double> allStates(const Gl& gl)
{
    QVector<double> out;
    for (GLenum e : {GLenum(GL_CURRENT_PROGRAM), GLenum(0x85B5), GLenum(GL_ARRAY_BUFFER_BINDING), GLenum(GL_ELEMENT_ARRAY_BUFFER_BINDING),
                     GLenum(GL_PIXEL_UNPACK_BUFFER_BINDING), GLenum(GL_ACTIVE_TEXTURE), GLenum(GL_UNPACK_ALIGNMENT), GLenum(GL_UNPACK_ROW_LENGTH),
                     GLenum(GL_UNPACK_SKIP_ROWS), GLenum(GL_UNPACK_SKIP_PIXELS), GLenum(GL_DEPTH_FUNC), GLenum(GL_DEPTH_WRITEMASK),
                     GLenum(GL_BLEND_SRC_RGB), GLenum(GL_BLEND_DST_RGB), GLenum(GL_BLEND_SRC_ALPHA), GLenum(GL_BLEND_DST_ALPHA),
                     GLenum(GL_BLEND_EQUATION_RGB), GLenum(GL_CULL_FACE_MODE), GLenum(GL_FRONT_FACE), GLenum(GL_DRAW_FRAMEBUFFER_BINDING),
                     GLenum(GL_READ_FRAMEBUFFER_BINDING), GLenum(GL_STENCIL_FUNC), GLenum(GL_STENCIL_WRITEMASK)}) {
        GLint v = -1;
        gl.GetIntegerv(e, &v);
        out << v;
    }
    for (GLenum e : {GLenum(GL_VIEWPORT), GLenum(GL_COLOR_WRITEMASK), GLenum(GL_SCISSOR_BOX), GLenum(GL_POLYGON_MODE)}) {
        GLint v[4] = {-1, -1, -1, -1};
        gl.GetIntegerv(e, v);
        for (GLint i : v)
            out << i;
    }
    for (GLenum e : {GLenum(GL_POLYGON_OFFSET_FACTOR), GLenum(GL_POLYGON_OFFSET_UNITS), GLenum(GL_LINE_WIDTH), GLenum(GL_DEPTH_CLEAR_VALUE)}) {
        GLfloat v = -1;
        gl.GetFloatv(e, &v);
        out << double(v);
    }
    for (GLenum e : {GLenum(GL_BLEND), GLenum(GL_DEPTH_TEST), GLenum(GL_CULL_FACE), GLenum(GL_POLYGON_OFFSET_FILL), GLenum(GL_STENCIL_TEST),
                     GLenum(GL_SCISSOR_TEST), GLenum(GL_DEPTH_CLAMP), GLenum(GL_MULTISAMPLE)})
        out << gl.IsEnabled(e);
    GLint unit = 0;
    gl.GetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    for (int i = 0; i < 4; ++i) {
        gl.ActiveTexture(GLenum(GL_TEXTURE0 + i));
        GLint v = -1;
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &v);
        out << v;
    }
    gl.ActiveTexture(GLenum(unit));
    return out;
}

// A camera at `eye` that looks along `forward`; 90 degrees, 0.5 to 100,000 ft, as a matrix in column order.
static void camera(Point eye, Point forward, Point up, double out[16])
{
    const Point right{forward.y * up.z - forward.z * up.y, forward.z * up.x - forward.x * up.z, forward.x * up.y - forward.y * up.x};
    const auto d = [](Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const double n = .5, f = 100000, a = (f + n) / (f - n), b = -2 * f * n / (f - n);
    const double rows[4][4] = {{right.x, right.y, right.z, -d(right, eye)},
                               {up.x, up.y, up.z, -d(up, eye)},
                               {a * forward.x, a * forward.y, a * forward.z, -a * d(forward, eye) + b},
                               {forward.x, forward.y, forward.z, -d(forward, eye)}};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[c * 4 + r] = rows[r][c];
}

// Where a point of the ship is in an 800 x 800 picture.
static QPointF seenAt(const double m[16], Point p)
{
    const double x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
    const double w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
    return QPointF((x / w + 1) * 400, (1 - y / w) * 400);
}

static TestFace faceOf(const QVector<Tri>& tris)
{
    TestFace f;
    QString why;
    CHECK(readTestFace(packed(QString(), {{tris, 1, 3}}), &f, &why));
    return f;
}

// The ship's own hull behind the pictures, in red, the way the game draws it: float corners in the ship's feet, one
// float matrix.
static void drawHull(const Gl& gl, const double m[16], const QVector<Tri>& tris)
{
    static const char* vs = "#version 150\nuniform mat4 m; in vec3 a; void main() { gl_Position = m * vec4(a, 1.0); }";
    static const char* fs = "#version 150\nout vec4 c; void main() { c = vec4(1.0, 0.0, 0.0, 1.0); }";
    const GLuint program = gl.CreateProgram();
    for (const auto& s : {qMakePair(GLenum(GL_VERTEX_SHADER), vs), qMakePair(GLenum(GL_FRAGMENT_SHADER), fs)}) {
        const GLuint shader = gl.CreateShader(s.first);
        gl.ShaderSource(shader, 1, &s.second, nullptr);
        gl.CompileShader(shader);
        gl.AttachShader(program, shader);
    }
    gl.BindAttribLocation(program, 0, "a");
    gl.LinkProgram(program);
    gl.UseProgram(program);
    float fm[16];
    for (int i = 0; i < 16; ++i)
        fm[i] = float(m[i]);
    gl.UniformMatrix4fv(gl.GetUniformLocation(program, "m"), 1, GL_FALSE, fm);
    QVector<float> at;
    for (const Tri& t : tris)
        for (const Point& p : t.p)
            at << float(p.x) << float(p.y) << float(p.z);
    GLuint array = 0, buffer = 0;
    gl.GenVertexArrays(1, &array);
    gl.BindVertexArray(array);
    gl.GenBuffers(1, &buffer);
    gl.BindBuffer(GL_ARRAY_BUFFER, buffer);
    gl.BufferData(GL_ARRAY_BUFFER, at.size() * 4, at.constData(), GL_STATIC_DRAW);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_TRUE);
    gl.DrawArrays(GL_TRIANGLES, 0, at.size() / 3);
}

static void testDrawing()
{
    QSurfaceFormat format; // the client's (OpenShoresMain@063e763 src/app/clients/scene/main.cpp:85-87, src/lib/graphics/auglsl.h:112-114)
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setVersion(3, 2);
    QOffscreenSurface surface;
    surface.setFormat(format);
    surface.create();
    TestPainter painter;
    TestPainter::Did did;
    QString why;
    double m[16];
    camera({0, 94, 6.5}, {0, 1, 0}, {0, 0, 1}, m);
    const TestFace onWall = faceOf(wall()), onPad = faceOf(pad());
    CHECK(!painter.paint(m, {onWall}, false, &did, &why));
    CHECK_SAYS(why, "no graphics context");

    auto context = std::make_unique<QOpenGLContext>();
    context->setFormat(format);
    CHECK(context->create() && context->makeCurrent(&surface));
    if (QOpenGLContext::currentContext() != context.get())
        return;
    Gl gl;
    CHECK(gl.resolve(context.get(), &why));
    const auto glClearColor = reinterpret_cast<void(APIENTRY*)(float, float, float, float)>(context->getProcAddress("glClearColor"));
    const auto glClear = reinterpret_cast<void(APIENTRY*)(GLbitfield)>(context->getProcAddress("glClear"));
    const auto glClearDepth = reinterpret_cast<void(APIENTRY*)(double)>(context->getProcAddress("glClearDepth"));
    const auto glViewport = reinterpret_cast<void(APIENTRY*)(GLint, GLint, GLsizei, GLsizei)>(context->getProcAddress("glViewport"));
    const auto glFrontFace = reinterpret_cast<void(APIENTRY*)(GLenum)>(context->getProcAddress("glFrontFace"));
    const auto glGenFramebuffers = reinterpret_cast<void(APIENTRY*)(GLsizei, GLuint*)>(context->getProcAddress("glGenFramebuffers"));
    const auto glBindFramebuffer = reinterpret_cast<void(APIENTRY*)(GLenum, GLuint)>(context->getProcAddress("glBindFramebuffer"));
    auto target = std::make_unique<QOpenGLFramebufferObject>(800, 800, QOpenGLFramebufferObject::CombinedDepthStencil);
    const auto begin = [&](double depth = 1) {
        target->bind();
        glViewport(0, 0, 800, 800);
        glClearColor(.5f, .5f, .5f, 1);
        glClearDepth(depth);
        gl.DepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glFrontFace(GL_CW); // as the game has it
    };
    const QColor gray(128, 128, 128), red(255, 0, 0);
    const QRect everywhere(0, 0, 800, 800);

    // On the wall, seen looking forward from 6 ft: the frame at the face's very edge, the arrow left and up, the word right.
    begin();
    drawHull(gl, m, wall());
    CHECK(painter.paint(m, {onWall}, false, &did, &why) && did.setUp && !did.foreign);
    QImage seen = target->toImage();
    seen.save(QDir(pictures()).filePath(QStringLiteral("wall.png")));
    const QPointF tl = seenAt(m, {-3, 100, 8}), br = seenAt(m, {3, 100, 5});
    CHECK(tl.x() < br.x() && tl.y() < br.y());
    const QRect on(QPoint(int(tl.x()) + 2, int(tl.y()) + 2), QPoint(int(br.x()) - 3, int(br.y()) - 3));
    for (const QPoint& corner : {on.topLeft(), on.topRight(), on.bottomLeft(), on.bottomRight()})
        CHECK(like(seen.pixelColor(corner), kFrame));
    CHECK(countOf(seen, everywhere, red) == 0); // all of the hull's face is covered
    CHECK(countOf(seen, everywhere, gray) >= 800 * 800 - int((br.x() - tl.x() + 2) * (br.y() - tl.y() + 2)));
    const QRect left(on.left(), on.top(), on.width() / 3, on.height()), right(on.left() + on.width() / 3, on.top(), on.width() * 2 / 3, on.height());
    CHECK(countOf(seen, left, kGreen) > 500 && countOf(seen, right, kGreen) == 0);
    CHECK(countOf(seen, right, kWhite) > 500 && countOf(seen, left, kWhite) == 0);
    const QRect upper(left.left(), left.top(), left.width(), left.height() / 2);
    CHECK(countOf(seen, upper, kGreen) > countOf(seen, left, kGreen) * 6 / 10);
    // Again: nothing is made a second time.
    CHECK(painter.paint(m, {onWall}, false, &did, &why) && !did.setUp);

    // From behind the wall it isn't there, and neither is it behind something nearer.
    double back[16];
    camera({0, 106, 6.5}, {0, -1, 0}, {0, 0, 1}, back);
    begin();
    CHECK(painter.paint(back, {onWall}, false, &did, &why));
    CHECK(countOf(target->toImage(), everywhere, gray) == 800 * 800);
    begin(.1);
    CHECK(painter.paint(m, {onWall, onPad}, false, &did, &why));
    CHECK(countOf(target->toImage(), everywhere, gray) == 800 * 800);

    // On its hull at every distance and slant, with the ship far from the camera's zero and turned: no red comes through.
    int worst = 0;
    for (double away : {2., 10., 60., 300., 1500.})
        for (double angle : {0., .5, 1., 1.4, 1.5}) {
            const double s = std::sin(angle), c = std::cos(angle);
            const Point corner{700, 900, 40};
            const QVector<Tri> hull = rectangle(corner, {away * c, away * s, 0}, {0, 0, away});
            const TestFace f = faceOf(hull);
            const Point middle = corner + Point{away * c / 2, away * s / 2, away / 2};
            double v[16];
            camera(middle + Point{0, -away, 0}, {0, 1, 0}, {0, 0, 1}, v);
            begin();
            drawHull(gl, v, hull);
            CHECK(countOf(target->toImage(), everywhere, red) > 0);
            CHECK(painter.paint(v, {f}, false, &did, &why));
            worst = qMax(worst, countOf(target->toImage(), everywhere, red));
        }
    std::printf("hull showing through a picture: at most %d of 640000 pixels\n", worst);
    CHECK(worst <= 4);

    // The pad and its cube, from behind and above: the bow side is orange and farther, so higher in the picture.
    double above[16];
    const double r = std::sqrt(.5);
    camera({1.5, 87, 6}, {0, r, -r}, {0, r, r}, above);
    begin();
    drawHull(gl, above, pad());
    CHECK(painter.paint(above, {onPad}, false, &did, &why));
    seen = target->toImage();
    seen.save(QDir(pictures()).filePath(QStringLiteral("pad.png")));
    const auto middleOf = [&](const QColor& color) {
        double sum = 0;
        int n = 0;
        for (int y = 0; y < 800; ++y)
            for (int x = 0; x < 800; ++x)
                if (like(seen.pixelColor(x, y), color, 12)) {
                    sum += y;
                    ++n;
                }
        CHECK(n > 300);
        return n ? sum / n : 0;
    };
    CHECK(middleOf(kOrange) < middleOf(kBlue) - 20);
    // The cube's corners are where they should be: 2 ft wide over the middle, from 0.4 ft up.
    for (double z : {1.4, 3.4}) {
        CHECK(like(seen.pixelColor(seenAt(above, {.2, 93, z}).toPoint()), kOrange));
        CHECK(like(seen.pixelColor(seenAt(above, {.2, 91, z}).toPoint()), kBlue));
    }

    // Solid or not: whether what comes later behind the cube is hidden by it. The picture never writes its depth.
    const auto behindCube = [&](bool solid) {
        begin();
        CHECK(painter.paint(above, {onPad}, solid, &did, &why));
        drawHull(gl, above, rectangle({-40, 95, -40}, {80, 0, 0}, {0, 0, 80})); // a wall beyond, as glass might be
        const QImage image = target->toImage();
        return countOf(image, everywhere, kOrange) + countOf(image, everywhere, kBlue);
    };
    CHECK(behindCube(false) == 0 && behindCube(true) > 1000);

    // Whatever the state was, it is the same after, with things made and without.
    TestPainter second;
    for (int round = 0; round < 3; ++round) {
        begin();
        GLuint name[4];
        gl.GenTextures(4, name);
        for (int i = 0; i < 4; ++i) {
            gl.ActiveTexture(GLenum(GL_TEXTURE0 + i));
            gl.BindTexture(GL_TEXTURE_2D, name[i]);
        }
        gl.ActiveTexture(GL_TEXTURE2);
        GLuint buffers[2], array;
        gl.GenBuffers(2, buffers);
        gl.GenVertexArrays(1, &array);
        gl.BindVertexArray(array);
        gl.BindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, buffers[1]);
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 2);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 77);
        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 3);
        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 5);
        gl.DepthFunc(round ? GL_LESS : GL_GREATER);
        gl.DepthMask(round == 1);
        gl.PolygonOffset(float(round) + .5f, 9.f);
        for (GLenum e : {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL})
            round % 2 ? gl.Enable(e) : gl.Disable(e);
        while (gl.GetError() != GL_NO_ERROR) {
        }
        const QVector<double> before = allStates(gl);
        CHECK(second.paint(above, {onPad, onWall}, round == 2, &did, &why) && did.setUp == (round == 0));
        CHECK(allStates(gl) == before);
        CHECK(gl.GetError() == GL_NO_ERROR);
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (GLenum p : {GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS})
            gl.PixelStorei(p, 0);
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }

    // An error of somebody else's that waited is told and isn't taken for ours; one of ours ends it, with the state as it was.
    begin();
    gl.Enable(0xFFFF);
    CHECK(painter.paint(m, {onWall}, false, &did, &why) && did.foreign == GL_INVALID_ENUM);
    GLuint broken = 0;
    glGenFramebuffers(1, &broken);
    glBindFramebuffer(GL_FRAMEBUFFER, broken);
    gl.ActiveTexture(GL_TEXTURE3);
    const QVector<double> before = allStates(gl);
    CHECK(!second.paint(m, {onWall}, false, &did, &why));
    CHECK_SAYS(why, "0x506");
    CHECK(allStates(gl) == before && gl.GetError() == GL_NO_ERROR);

    // The window's context goes and another one comes, as after a reconnect.
    target.reset();
    context.reset();
    context = std::make_unique<QOpenGLContext>();
    context->setFormat(format);
    CHECK(context->create() && context->makeCurrent(&surface));
    target = std::make_unique<QOpenGLFramebufferObject>(800, 800, QOpenGLFramebufferObject::CombinedDepthStencil);
    begin();
    CHECK(painter.paint(m, {onWall}, false, &did, &why) && did.setUp);
    CHECK(countOf(target->toImage(), everywhere, kFrame) > 500);
    target.reset();

    // 32 faces with cubes: what one ship costs at most.
    QVector<TestFace> most(32, onPad);
    painter.paint(above, most, false, &did, &why);
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < 200; ++i)
        painter.paint(above, most, false, &did, &why);
    std::printf("32 faces with cubes: %.2f ms a ship\n", double(clock.nsecsElapsed()) / 1e6 / 200);
}

static void testCoexist()
{
    QString why;
    CHECK(!shouldStayIdleForOtherHooks(QString(), QString(), {}, &why, QString()));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("live-displays.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {}, &why, QStringLiteral("hull-volume.dll")));
    CHECK(!shouldStartLoader(0, 1, 0x1000, true));
    CHECK(!shouldStartLoader(0x1000, -1, 0x1000, true));
    CHECK(!shouldStartLoader(0x1000, 1, 0x1000, false));
    CHECK(shouldStartLoader(0x1000, 1, 0x1000, true));
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    testCoexist();
    testSwap();
    testUnknownBuild();
    testBinding("2.0.9");
    testBinding("2.0.9.1");
    testTags();
    testFaces();
    testShip();
    testPictureItself();
    testDrawing();
    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
