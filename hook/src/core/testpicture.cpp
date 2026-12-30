// SPDX-License-Identifier: MIT
#include "testpicture.h"

#include <QFontMetrics>
#include <QOpenGLContext>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
#include <cstddef>

#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif

namespace {

const QColor kGround(16, 24, 32), kFrame(255, 176, 0), kCross(72, 88, 104), kArrow(64, 224, 96), kWord(255, 255, 255);
constexpr float kCube[3] = {0.31f, 0.78f, 1.0f}, kBow[3] = {1.0f, 0.43f, 0.0f};

struct Vertex
{
    float at[3];
    float uv[2];
    float color[3];
};

constexpr int kPictureVertices = 6;
constexpr int kEdges = 12, kEdgeVertices = 36;
constexpr float kEdgeThick = 1.f / 40;

const char* const kVertexShader = R"(#version 150
uniform mat4 u_place;
in vec3 a_at;
in vec2 a_uv;
in vec3 a_color;
out vec2 v_uv;
out vec3 v_color;
void main()
{
    v_uv = a_uv;
    v_color = a_color;
    gl_Position = u_place * vec4(a_at, 1.0);
}
)";
const char* const kFragmentShader = R"(#version 150
uniform sampler2D u_picture;
uniform int u_textured;
in vec2 v_uv;
in vec3 v_color;
out vec4 o_color;
void main()
{
    o_color = vec4(u_textured != 0 ? texture(u_picture, v_uv).rgb : v_color, 1.0);
}
)";

// The twelve edges of a cube from (-0.5, -0.5, 0) to (0.5, 0.5, 1): the middle of each, its direction (0 x, 1 y,
// 2 z), and whether it is on the bow side (+y).
struct Edge
{
    float middle[3];
    int along;
    bool bow;
};
const Edge kCubeEdges[kEdges] = {
    {{0, .5f, 0}, 0, true},       {{0, .5f, 1}, 0, true},      {{-.5f, .5f, .5f}, 2, true}, {{.5f, .5f, .5f}, 2, true},
    {{0, -.5f, 0}, 0, false},     {{0, -.5f, 1}, 0, false},    {{-.5f, 0, 0}, 1, false},    {{.5f, 0, 0}, 1, false},
    {{-.5f, 0, 1}, 1, false},     {{.5f, 0, 1}, 1, false},     {{-.5f, -.5f, .5f}, 2, false}, {{.5f, -.5f, .5f}, 2, false},
};

QVector<Vertex> vertices()
{
    QVector<Vertex> out;
    out.reserve(kPictureVertices + kEdges * kEdgeVertices);
    // The picture: a unit square, bottom left at 0, drawn clockwise like the game's own faces. The picture's first
    // row is its top.
    const auto corner = [](float x, float y) { return Vertex{{x, y, 0}, {x, 1 - y}, {1, 1, 1}}; };
    out << corner(0, 0) << corner(0, 1) << corner(1, 1) << corner(1, 1) << corner(1, 0) << corner(0, 0);
    for (const Edge& e : kCubeEdges) {
        float half[3] = {kEdgeThick / 2, kEdgeThick / 2, kEdgeThick / 2};
        half[e.along] = .5f + kEdgeThick / 2;
        const float* color = e.bow ? kBow : kCube;
        for (int axis = 0; axis < 3; ++axis)
            for (int side = -1; side <= 1; side += 2) {
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                static const int square[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {1, 1}, {-1, 1}, {-1, -1}};
                for (const auto& s : square) {
                    Vertex x{{e.middle[0], e.middle[1], e.middle[2]}, {0, 0}, {color[0], color[1], color[2]}};
                    x.at[axis] += float(side) * half[axis];
                    x.at[u] += float(s[0]) * half[u];
                    x.at[v] += float(s[1]) * half[v];
                    out << x;
                }
            }
    }
    return out;
}

// ship * (a frame of three axes and an origin, in the ship's feet), in double and only then in float.
void placed(const double ship[16], const double x[3], const double y[3], const double z[3], const double origin[3],
            float out[16])
{
    const double local[16] = {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, z[0], z[1], z[2], 0, origin[0], origin[1], origin[2], 1};
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row) {
            double sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += ship[k * 4 + row] * local[column * 4 + k];
            out[column * 4 + row] = float(sum);
        }
}

// How far off a point is, as the graphics card has it (its w).
double farness(const double ship[16], const double at[3])
{
    return ship[3] * at[0] + ship[7] * at[1] + ship[11] * at[2] + ship[15];
}

// Reads the states that drawing here touches, and puts them back when it goes.
class Kept
{
public:
    explicit Kept(const Gl& gl) : m_gl(gl)
    {
        gl.GetIntegerv(GL_CURRENT_PROGRAM, &m_program);
        gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_array);
        gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_buffer);
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &m_unpackBuffer);
        gl.GetIntegerv(GL_ACTIVE_TEXTURE, &m_unit);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture);
        for (int i = 0; i < 4; ++i)
            gl.GetIntegerv(kUnpack[i], &m_unpack[i]);
        for (int i = 0; i < 4; ++i)
            m_on[i] = gl.IsEnabled(kSwitches[i]);
        gl.GetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
        gl.GetIntegerv(GL_DEPTH_WRITEMASK, &m_depthMask);
        gl.GetFloatv(GL_POLYGON_OFFSET_FACTOR, &m_offsetFactor);
        gl.GetFloatv(GL_POLYGON_OFFSET_UNITS, &m_offsetUnits);
    }
    ~Kept()
    {
        m_gl.PolygonOffset(m_offsetFactor, m_offsetUnits);
        m_gl.DepthMask(GLboolean(m_depthMask != 0));
        m_gl.DepthFunc(GLenum(m_depthFunc));
        for (int i = 0; i < 4; ++i)
            m_on[i] ? m_gl.Enable(kSwitches[i]) : m_gl.Disable(kSwitches[i]);
        for (int i = 0; i < 4; ++i)
            m_gl.PixelStorei(kUnpack[i], m_unpack[i]);
        m_gl.ActiveTexture(GL_TEXTURE0);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_texture));
        m_gl.ActiveTexture(GLenum(m_unit));
        m_gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(m_unpackBuffer));
        m_gl.BindVertexArray(GLuint(m_array));
        m_gl.BindBuffer(GL_ARRAY_BUFFER, GLuint(m_buffer));
        m_gl.UseProgram(GLuint(m_program));
    }
    Kept(const Kept&) = delete;
    Kept& operator=(const Kept&) = delete;

private:
    static constexpr GLenum kUnpack[4] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS};
    static constexpr GLenum kSwitches[4] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL};
    const Gl& m_gl;
    GLint m_program = 0, m_array = 0, m_buffer = 0, m_unpackBuffer = 0, m_unit = 0, m_texture = 0;
    GLint m_unpack[4] = {}, m_depthFunc = 0, m_depthMask = 0;
    GLboolean m_on[4] = {};
    GLfloat m_offsetFactor = 0, m_offsetUnits = 0;
};

// The first error that waits, after reading them all; 0 if none.
GLenum takeErrors(const Gl& gl)
{
    GLenum first = 0;
    for (int i = 0; i < 16; ++i) { // a lost context answers with an error for ever
        const GLenum e = gl.GetError();
        if (e == GL_NO_ERROR)
            break;
        if (!first)
            first = e;
    }
    return first;
}

QString hex(GLenum e)
{
    return QStringLiteral("0x%1").arg(e, 0, 16);
}

quint32 sizeKey(const QSize& s)
{
    return quint32(s.width()) << 16 | quint32(s.height());
}

} // namespace

QSize testPictureSize(double width, double height)
{
    constexpr int most = 1024, least = 32;
    if (!(width > 0) || !(height > 0))
        return QSize(least, least);
    if (width >= height)
        return QSize(most, std::clamp(int(std::lround(most * height / width)), least, most));
    return QSize(std::clamp(int(std::lround(most * width / height)), least, most), most);
}

QImage testPicture(const QSize& size)
{
    QImage image(size, QImage::Format_RGBA8888);
    image.fill(kGround);
    const int w = size.width(), h = size.height(), small = std::min(w, h);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(kCross, std::max(1, small / 160)));
    p.drawLine(0, 0, w, h);
    p.drawLine(0, h, w, 0);

    // The arrow on the left and the word beside it, or one above the other on a tall face.
    const bool wide = w >= h * 3 / 2;
    const QRectF arrow = wide ? QRectF(w * .08, h * .15, w * .2, h * .7) : QRectF(w * .3, h * .1, w * .4, h * .42);
    const QRectF word = wide ? QRectF(w * .34, h * .15, w * .58, h * .7) : QRectF(w * .1, h * .58, w * .8, h * .32);
    const double head = std::min(arrow.width(), arrow.height() * .5);
    const double x = arrow.center().x();
    QPainterPath path;
    path.moveTo(x, arrow.top());
    path.lineTo(x + head / 2, arrow.top() + head);
    path.lineTo(x + head / 6, arrow.top() + head);
    path.lineTo(x + head / 6, arrow.bottom());
    path.lineTo(x - head / 6, arrow.bottom());
    path.lineTo(x - head / 6, arrow.top() + head);
    path.lineTo(x - head / 2, arrow.top() + head);
    path.closeSubpath();
    p.fillPath(path, kArrow);

    const QString text = QStringLiteral("TEST");
    QFont font(QStringLiteral("Arial"));
    font.setBold(true);
    font.setPixelSize(100);
    const QFontMetrics at100(font);
    const double wideAt100 = std::max(1, at100.horizontalAdvance(text)), highAt100 = std::max(1, at100.height());
    font.setPixelSize(std::max(6, int(100 * std::min(word.width() / wideAt100, word.height() / highAt100))));
    p.setFont(font);
    p.setPen(kWord);
    p.drawText(word, Qt::AlignCenter, text);

    // The frame, sharp and to the last pixel.
    p.setRenderHint(QPainter::Antialiasing, false);
    const int t = std::max(3, small / 40);
    p.fillRect(0, 0, w, t, kFrame);
    p.fillRect(0, h - t, w, t, kFrame);
    p.fillRect(0, 0, t, h, kFrame);
    p.fillRect(w - t, 0, t, h, kFrame);
    return image;
}

bool Gl::resolve(QOpenGLContext* context, QString* why)
{
    const QSurfaceFormat format = context->format();
    if (context->isOpenGLES() || format.version() < qMakePair(3, 2)) {
        *why = QStringLiteral("the graphics are OpenGL %1.%2%3, not 3.2 or later")
                   .arg(format.majorVersion()).arg(format.minorVersion())
                   .arg(context->isOpenGLES() ? QStringLiteral(" ES") : QString());
        return false;
    }
#define DRYDOCK_GL_RESOLVE(result, name, arguments)                                                \
    name = reinterpret_cast<result(APIENTRY*) arguments>(context->getProcAddress("gl" #name));     \
    if (!name) {                                                                                   \
        *why = QStringLiteral("the graphics driver has no gl" #name);                              \
        return false;                                                                              \
    }
    DRYDOCK_GL_FUNCTIONS(DRYDOCK_GL_RESOLVE)
#undef DRYDOCK_GL_RESOLVE
    return true;
}

bool TestPainter::make(Objects* o, QString* why)
{
    const Gl& gl = o->gl;
    const auto shader = [&](GLenum type, const char* source) {
        const GLuint s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &source, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        gl.AttachShader(o->program, s);
        gl.DeleteShader(s); // goes with the program
        return ok != 0;
    };
    o->program = gl.CreateProgram();
    const bool compiled = shader(GL_VERTEX_SHADER, kVertexShader) & shader(GL_FRAGMENT_SHADER, kFragmentShader);
    gl.BindAttribLocation(o->program, 0, "a_at");
    gl.BindAttribLocation(o->program, 1, "a_uv");
    gl.BindAttribLocation(o->program, 2, "a_color");
    gl.LinkProgram(o->program);
    GLint linked = 0;
    gl.GetProgramiv(o->program, GL_LINK_STATUS, &linked);
    if (!compiled || !linked) {
        *why = QStringLiteral("the shader couldn't be built");
        return false;
    }
    o->place = gl.GetUniformLocation(o->program, "u_place");
    o->textured = gl.GetUniformLocation(o->program, "u_textured");
    gl.UseProgram(o->program);
    gl.Uniform1i(gl.GetUniformLocation(o->program, "u_picture"), 0);

    const QVector<Vertex> all = vertices();
    gl.GenVertexArrays(1, &o->array);
    gl.BindVertexArray(o->array);
    gl.GenBuffers(1, &o->buffer);
    gl.BindBuffer(GL_ARRAY_BUFFER, o->buffer);
    gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(all.size()) * GLsizeiptr(sizeof(Vertex)), all.constData(), GL_STATIC_DRAW);
    const auto attribute = [&](GLuint which, GLint numbers, size_t at) {
        gl.EnableVertexAttribArray(which);
        gl.VertexAttribPointer(which, numbers, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void*>(at));
    };
    attribute(0, 3, offsetof(Vertex, at));
    attribute(1, 2, offsetof(Vertex, uv));
    attribute(2, 3, offsetof(Vertex, color));
    return true;
}

void TestPainter::draw(const Objects& o, const double ship[16], const QVector<TestFace>& faces, bool solid)
{
    const Gl& gl = o.gl;
    QVector<QPair<double, const TestFace*>> order; // the farthest first
    for (const TestFace& f : faces) {
        double middle[3];
        for (int i = 0; i < 3; ++i)
            middle[i] = f.corner[i] + f.right[i] * f.width / 2 + f.up[i] * f.height / 2;
        order.append(qMakePair(farness(ship, middle), &f));
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

    gl.UseProgram(o.program);
    gl.BindVertexArray(o.array);
    gl.Disable(GL_BLEND);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LEQUAL);
    for (const auto& next : order) {
        const TestFace& f = *next.second;
        float place[16];
        double x[3], y[3];
        for (int i = 0; i < 3; ++i) {
            x[i] = f.right[i] * f.width;
            y[i] = f.up[i] * f.height;
        }
        // The picture, just before the face it lies on, and only seen from where the game shows that face: which
        // side of a triangle is its front is left as the game has it.
        placed(ship, x, y, f.front, f.corner, place);
        gl.UniformMatrix4fv(o.place, 1, GL_FALSE, place);
        gl.Uniform1i(o.textured, 1);
        gl.BindTexture(GL_TEXTURE_2D, o.pictures.value(sizeKey(testPictureSize(f.width, f.height))));
        gl.DepthMask(GL_FALSE);
        gl.Enable(GL_CULL_FACE);
        gl.Enable(GL_POLYGON_OFFSET_FILL);
        gl.PolygonOffset(-2.f, -8.f);
        gl.DrawArrays(GL_TRIANGLES, 0, kPictureVertices);
        if (!f.level)
            continue;

        // The cube, square to the ship, half as wide as the face's shorter side and a little above it.
        const double side = std::min(f.width, f.height) / 2;
        const double origin[3] = {f.corner[0] + (x[0] + y[0]) / 2, f.corner[1] + (x[1] + y[1]) / 2,
                                  f.corner[2] + (x[2] + y[2]) / 2 + side * .2};
        const double cx[3] = {side, 0, 0}, cy[3] = {0, side, 0}, cz[3] = {0, 0, side};
        placed(ship, cx, cy, cz, origin, place);
        gl.UniformMatrix4fv(o.place, 1, GL_FALSE, place);
        gl.Uniform1i(o.textured, 0);
        gl.DepthMask(GLboolean(solid));
        gl.Disable(GL_CULL_FACE);
        gl.Disable(GL_POLYGON_OFFSET_FILL);
        QVector<QPair<double, int>> edges;
        for (int e = 0; e < kEdges; ++e) {
            const double at[3] = {origin[0] + side * double(kCubeEdges[e].middle[0]), origin[1] + side * double(kCubeEdges[e].middle[1]),
                                  origin[2] + side * double(kCubeEdges[e].middle[2])};
            edges.append(qMakePair(farness(ship, at), e));
        }
        std::stable_sort(edges.begin(), edges.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (const auto& e : edges)
            gl.DrawArrays(GL_TRIANGLES, kPictureVertices + e.second * kEdgeVertices, kEdgeVertices);
    }
}

bool TestPainter::paint(const double ship[16], const QVector<TestFace>& faces, bool solid, Did* did, QString* why)
{
    *did = Did();
    QOpenGLContext* const context = QOpenGLContext::currentContext();
    if (!context) {
        *why = QStringLiteral("there is no graphics context");
        return false;
    }
    auto it = m_objects.find(context);
    const bool fresh = it == m_objects.end();
    if (fresh) {
        Objects o;
        if (!o.gl.resolve(context, why))
            return false;
        it = m_objects.insert(context, o);
        // Its objects end with it: after a reconnect or a new window everything is made again.
        QObject::connect(context, &QOpenGLContext::aboutToBeDestroyed, &m_watch, [this, context] { m_objects.remove(context); },
                         Qt::DirectConnection);
    }
    Objects& o = *it;
    const Gl& gl = o.gl;
    did->foreign = takeErrors(gl);
    bool made = true;
    {
        const Kept kept(gl);
        if (fresh) {
            did->setUp = true;
            made = make(&o, why);
        }
        for (const TestFace& f : faces) {
            const QSize size = testPictureSize(f.width, f.height);
            if (!made || o.pictures.contains(sizeKey(size)))
                continue;
            did->setUp = true;
            const QImage image = testPicture(size);
            GLuint texture = 0;
            gl.GenTextures(1, &texture);
            gl.BindTexture(GL_TEXTURE_2D, texture);
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
            gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size.width(), size.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, image.constBits());
            gl.GenerateMipmap(GL_TEXTURE_2D);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            o.pictures.insert(sizeKey(size), texture);
        }
        if (made)
            draw(o, ship, faces, solid);
    }
    const GLenum error = takeErrors(gl);
    if (made && !error)
        return true;
    if (made)
        *why = QStringLiteral("graphics error %1").arg(hex(error));
    // Nothing is drawn after this, so nothing of ours is left on the card.
    for (auto p = o.pictures.cbegin(); p != o.pictures.cend(); ++p)
        gl.DeleteTextures(1, &p.value());
    if (o.buffer)
        gl.DeleteBuffers(1, &o.buffer);
    if (o.array)
        gl.DeleteVertexArrays(1, &o.array);
    if (o.program)
        gl.DeleteProgram(o.program);
    takeErrors(gl);
    m_objects.erase(it);
    return false;
}
