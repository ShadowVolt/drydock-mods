// SPDX-License-Identifier: MIT
#include "gl.h"

#include "modlimits.h"

#include <QObject>
#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QSurfaceFormat>
#include <qopengl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER_BINDING
#define GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#endif
#ifndef GL_BLEND_SRC_RGB
#define GL_BLEND_SRC_RGB 0x80C9
#endif
#ifndef GL_BLEND_DST_RGB
#define GL_BLEND_DST_RGB 0x80C8
#endif

namespace draw {

namespace {

#define OSM_GL_PROCS(F) \
    F(void, ActiveTexture, (GLenum)) \
    F(void, AttachShader, (GLuint, GLuint)) \
    F(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, BindBuffer, (GLenum, GLuint)) \
    F(void, BindTexture, (GLenum, GLuint)) \
    F(void, BindVertexArray, (GLuint)) \
    F(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    F(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    F(void, CompileShader, (GLuint)) \
    F(GLuint, CreateProgram, ()) \
    F(GLuint, CreateShader, (GLenum)) \
    F(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    F(void, DeleteProgram, (GLuint)) \
    F(void, DeleteShader, (GLuint)) \
    F(void, DeleteTextures, (GLsizei, const GLuint*)) \
    F(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    F(void, DepthFunc, (GLenum)) \
    F(void, DepthMask, (GLboolean)) \
    F(void, Disable, (GLenum)) \
    F(void, DisableVertexAttribArray, (GLuint)) \
    F(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    F(void, Enable, (GLenum)) \
    F(void, EnableVertexAttribArray, (GLuint)) \
    F(void, GenBuffers, (GLsizei, GLuint*)) \
    F(void, GenTextures, (GLsizei, GLuint*)) \
    F(void, GenVertexArrays, (GLsizei, GLuint*)) \
    F(void, GenerateMipmap, (GLenum)) \
    F(GLenum, GetError, ()) \
    F(void, GetFloatv, (GLenum, GLfloat*)) \
    F(void, GetIntegerv, (GLenum, GLint*)) \
    F(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    F(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    F(GLint, GetUniformLocation, (GLuint, const char*)) \
    F(GLboolean, IsEnabled, (GLenum)) \
    F(void, LinkProgram, (GLuint)) \
    F(void, PixelStorei, (GLenum, GLint)) \
    F(void, PolygonOffset, (GLfloat, GLfloat)) \
    F(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    F(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    F(void, TexParameteri, (GLenum, GLenum, GLint)) \
    F(void, Uniform1i, (GLint, GLint)) \
    F(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct GlProcs
{
#define OSM_GL_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_GL_PROCS(OSM_GL_FIELD)
#undef OSM_GL_FIELD

    bool resolve(QOpenGLContext* ctx, QString* why)
    {
        const QSurfaceFormat fmt = ctx->format();
        if (ctx->isOpenGLES() || fmt.version() < qMakePair(3, 2)) {
            if (why)
                *why = QStringLiteral("the graphics are OpenGL %1.%2%3, not 3.2 or later")
                           .arg(fmt.majorVersion())
                           .arg(fmt.minorVersion())
                           .arg(ctx->isOpenGLES() ? QStringLiteral(" ES") : QString());
            return false;
        }
#define OSM_GL_LOAD(ret, name, args)                                                           \
    name = reinterpret_cast<ret(APIENTRY*) args>(ctx->getProcAddress("gl" #name));             \
    if (!name) {                                                                               \
        if (why)                                                                               \
            *why = QStringLiteral("the graphics driver has no gl" #name);                      \
        return false;                                                                          \
    }
        OSM_GL_PROCS(OSM_GL_LOAD)
#undef OSM_GL_LOAD
        return true;
    }
};

struct State
{
    GlProcs gl;
    GLuint panelProg = 0, pieceProg = 0;
    GLint panelMvp = -1, panelTex = -1, panelCut = -1;
    GLint pieceMvp = -1, pieceViewport = -1, pieceMode = -1, pieceTex = -1;
    GLuint vao = 0, vbo = 0;
    GLuint letterTex = 0;
    int letterRev = -1;
    QVector<OsmDisplay> pendingDrop;
    std::shared_ptr<QObject> watch;
};

QHash<const Painter*, std::shared_ptr<State>>& states()
{
    static QHash<const Painter*, std::shared_ptr<State>> s;
    return s;
}

const char* const kPanelVS = R"(#version 150
uniform mat4 u_mvp;
in vec3 a_at;
in vec2 a_uv;
out vec2 v_uv;
void main()
{
    v_uv = a_uv;
    gl_Position = u_mvp * vec4(a_at, 1.0);
}
)";

const char* const kPanelFS = R"(#version 150
uniform sampler2D u_tex;
uniform vec2 u_cut; // x: pixels with no more alpha than this are left out
in vec2 v_uv;
out vec4 o_color;
void main()
{
    vec4 c = texture(u_tex, v_uv);
    if (c.a <= u_cut.x)
        discard;
    o_color = c;
}
)";

const char* const kPieceVS = R"(#version 150
uniform mat4 u_mvp;
uniform vec2 u_viewport;
uniform int u_mode;
in vec3 a_at;
in vec3 a_to;
in vec2 a_across;
in vec2 a_uv;
in vec4 a_rgba;
out vec2 v_uv;
out vec4 v_rgba;
void main()
{
    v_uv = a_uv;
    v_rgba = a_rgba;
    vec4 clip = u_mvp * vec4(a_at, 1.0);
    if (u_mode == 0) {
        vec4 other = u_mvp * vec4(a_to, 1.0);
        if (clip.w <= 0.001 && other.w <= 0.001) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
        if (clip.w <= 0.001) {
            float t = (0.001 - clip.w) / (other.w - clip.w);
            clip = mix(clip, other, t);
        } else if (other.w <= 0.001) {
            float t = (0.001 - other.w) / (clip.w - other.w);
            other = mix(other, clip, t);
        }
        vec2 p0 = (clip.xy / clip.w) * (u_viewport * 0.5);
        vec2 p1 = (other.xy / other.w) * (u_viewport * 0.5);
        vec2 d = p1 - p0;
        float len = length(d);
        vec2 perp = len > 1e-4 ? vec2(-d.y, d.x) / len : vec2(0.0, 1.0);
        clip.xy += (perp * a_across.y) * (2.0 / max(u_viewport, vec2(1.0))) * clip.w;
    } else if (u_mode == 1) {
        clip.xy += a_across * (2.0 / max(u_viewport, vec2(1.0))) * clip.w;
    } else if (u_mode == 3) {
        vec3 right = vec3(u_mvp[0][0], u_mvp[1][0], u_mvp[2][0]);
        vec3 up = vec3(u_mvp[0][1], u_mvp[1][1], u_mvp[2][1]);
        float rl = length(right);
        float ul = length(up);
        right = rl > 1e-6 ? right / rl : vec3(1.0, 0.0, 0.0);
        up = ul > 1e-6 ? up / ul : vec3(0.0, 1.0, 0.0);
        clip = u_mvp * vec4(a_at + right * a_across.x + up * a_across.y, 1.0);
    }
    gl_Position = clip;
}
)";

const char* const kPieceFS = R"(#version 150
uniform sampler2D u_tex;
uniform int u_mode;
in vec2 v_uv;
in vec4 v_rgba;
out vec4 o_color;
void main()
{
    if (u_mode == 1) {
        if (dot(v_uv, v_uv) > 1.0)
            discard;
        o_color = v_rgba;
    } else if (u_mode == 3) {
        float a = texture(u_tex, v_uv).a;
        if (a <= 0.01)
            discard;
        o_color = vec4(v_rgba.rgb, v_rgba.a * a);
    } else if (u_mode == 4) {
        vec4 c = texture(u_tex, v_uv);
        if (c.a <= 0.001)
            discard;
        o_color = c;
    } else {
        o_color = v_rgba;
    }
}
)";

class KeptGl
{
public:
    explicit KeptGl(const GlProcs& gl) : m_gl(gl)
    {
        gl.GetIntegerv(GL_CURRENT_PROGRAM, &m_program);
        gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
        gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_vbo);
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &m_pbo);
        gl.GetIntegerv(GL_ACTIVE_TEXTURE, &m_unit);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &m_tex);
        for (int i = 0; i < 4; ++i)
            gl.GetIntegerv(kUnpack[i], &m_unpack[i]);
        for (int i = 0; i < 4; ++i)
            m_on[i] = gl.IsEnabled(kSwitches[i]);
        gl.GetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
        gl.GetIntegerv(GL_DEPTH_WRITEMASK, &m_depthMask);
        gl.GetIntegerv(GL_BLEND_SRC_RGB, &m_blendSrcRgb);
        gl.GetIntegerv(GL_BLEND_DST_RGB, &m_blendDstRgb);
        gl.GetIntegerv(GL_BLEND_SRC_ALPHA, &m_blendSrcAlpha);
        gl.GetIntegerv(GL_BLEND_DST_ALPHA, &m_blendDstAlpha);
        gl.GetFloatv(GL_POLYGON_OFFSET_FACTOR, &m_offFactor);
        gl.GetFloatv(GL_POLYGON_OFFSET_UNITS, &m_offUnits);
    }
    ~KeptGl()
    {
        m_gl.PolygonOffset(m_offFactor, m_offUnits);
        m_gl.BlendFuncSeparate(GLenum(m_blendSrcRgb), GLenum(m_blendDstRgb), GLenum(m_blendSrcAlpha), GLenum(m_blendDstAlpha));
        m_gl.DepthMask(GLboolean(m_depthMask != 0));
        m_gl.DepthFunc(GLenum(m_depthFunc));
        for (int i = 0; i < 4; ++i)
            m_on[i] ? m_gl.Enable(kSwitches[i]) : m_gl.Disable(kSwitches[i]);
        for (int i = 0; i < 4; ++i)
            m_gl.PixelStorei(kUnpack[i], m_unpack[i]);
        m_gl.ActiveTexture(GL_TEXTURE0);
        m_gl.BindTexture(GL_TEXTURE_2D, GLuint(m_tex));
        m_gl.ActiveTexture(GLenum(m_unit));
        m_gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, GLuint(m_pbo));
        m_gl.BindVertexArray(GLuint(m_vao));
        m_gl.BindBuffer(GL_ARRAY_BUFFER, GLuint(m_vbo));
        m_gl.UseProgram(GLuint(m_program));
    }
    KeptGl(const KeptGl&) = delete;
    KeptGl& operator=(const KeptGl&) = delete;

private:
    static constexpr GLenum kUnpack[4] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS};
    static constexpr GLenum kSwitches[4] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL};
    const GlProcs& m_gl;
    GLint m_program = 0, m_vao = 0, m_vbo = 0, m_pbo = 0, m_unit = 0, m_tex = 0;
    GLint m_unpack[4] = {}, m_depthFunc = 0, m_depthMask = 0, m_blendSrcRgb = 0, m_blendDstRgb = 0, m_blendSrcAlpha = 0, m_blendDstAlpha = 0;
    GLboolean m_on[4] = {};
    GLfloat m_offFactor = 0, m_offUnits = 0;
};

GLenum drainErrors(const GlProcs& gl)
{
    GLenum first = 0;
    for (int i = 0; i < 16; ++i) {
        const GLenum e = gl.GetError();
        if (e == GL_NO_ERROR)
            break;
        if (!first)
            first = e;
    }
    return first;
}

GLuint compileProgram(const GlProcs& gl, const char* vs, const char* fs, std::initializer_list<const char*> attribs, QString* why)
{
    const auto compile = [&](GLenum type, const char* src) -> GLuint {
        const GLuint s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &src, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            gl.DeleteShader(s);
            return 0;
        }
        return s;
    };
    const GLuint v = compile(GL_VERTEX_SHADER, vs);
    const GLuint f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) {
        if (v)
            gl.DeleteShader(v);
        if (f)
            gl.DeleteShader(f);
        if (why)
            *why = QStringLiteral("the shader couldn't be compiled");
        return 0;
    }
    const GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, v);
    gl.AttachShader(prog, f);
    GLuint idx = 0;
    for (const char* name : attribs)
        gl.BindAttribLocation(prog, idx++, name);
    gl.LinkProgram(prog);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    GLint linked = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        gl.DeleteProgram(prog);
        if (why)
            *why = QStringLiteral("the shader couldn't be linked");
        return 0;
    }
    return prog;
}

void uploadImage(const GlProcs& gl, const QImage& image, GLuint tex, bool mipmaps)
{
    const QImage rgba = image.format() == QImage::Format_RGBA8888 ? image : image.convertToFormat(QImage::Format_RGBA8888);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, rgba.bytesPerLine() / 4);
    gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    if (mipmaps) {
        gl.GenerateMipmap(GL_TEXTURE_2D);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// Multiply row-major `pmv` by row-major `local`, output column-major floats for GLSL.
void mvpOf(const double pmv[16], const double local[16], float out[16])
{
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
                sum += pmv[row * 4 + k] * local[k * 4 + col];
            out[col * 4 + row] = float(sum);
        }
}

// Multiply row-major `pmv` by column-major `partMat` (OsmMesh / partTransform), output row-major `out`.
void mulRowCol(const double pmv[16], const float partMat[16], double out[16])
{
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
                sum += pmv[row * 4 + k] * double(partMat[col * 4 + k]);
            out[row * 4 + col] = sum;
        }
}

double farness(const double pmv[16], const double at[3])
{
    return pmv[12] * at[0] + pmv[13] * at[1] + pmv[14] * at[2] + pmv[15];
}

double det3(double a00, double a01, double a02, double a10, double a11, double a12, double a20, double a21, double a22)
{
    return a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
}

} // namespace

Pictures::Pictures(Uploads uploads) : m_uploads(std::move(uploads)) {}

uint32_t Pictures::of(const Shown& panel)
{
    if (!panel.steps)
        return 0;
    auto it = m_kept.find(panel.display);
    if (it != m_kept.end() && it->drawing == panel.panelDrawing && it->drawing != 0 && it->steps == *panel.steps)
        return it->texture;

    float w = 1.f, h = 1.f;
    if (panel.face)
        panel.face->displaySides(&w, &h);
    const QImage image = paint(*panel.steps, panelSize(w, h));
    const uint32_t was = it != m_kept.end() ? it->texture : 0;
    const uint32_t tex = m_uploads.put ? m_uploads.put(image, was) : 0;
    if (it != m_kept.end()) {
        it->texture = tex;
        it->drawing = panel.panelDrawing;
        it->steps = *panel.steps;
    } else {
        m_kept.insert(panel.display, Kept{tex, panel.panelDrawing, *panel.steps});
    }
    return tex;
}

void Pictures::forget(OsmDisplay display)
{
    const auto it = m_kept.find(display);
    if (it == m_kept.end())
        return;
    if (m_uploads.drop && it->texture)
        m_uploads.drop(it->texture);
    m_kept.erase(it);
}

void Pictures::contextGone()
{
    m_kept.clear();
}

bool eyeOf(const double pmv[16], double eye[3])
{
    if (!pmv || !eye)
        return false;
    const double persp = std::sqrt(pmv[12] * pmv[12] + pmv[13] * pmv[13] + pmv[14] * pmv[14]);
    if (!std::isfinite(persp) || persp < 1e-9)
        return false;

    const double a00 = pmv[0], a01 = pmv[1], a02 = pmv[2], b0 = -pmv[3];
    const double a10 = pmv[4], a11 = pmv[5], a12 = pmv[6], b1 = -pmv[7];
    const double a20 = pmv[12], a21 = pmv[13], a22 = pmv[14], b2 = -pmv[15];
    const double d = det3(a00, a01, a02, a10, a11, a12, a20, a21, a22);
    if (!std::isfinite(d) || std::fabs(d) < 1e-12)
        return false;

    const double x = det3(b0, a01, a02, b1, a11, a12, b2, a21, a22) / d;
    const double y = det3(a00, b0, a02, a10, b1, a12, a20, b2, a22) / d;
    const double z = det3(a00, a01, b0, a10, a11, b1, a20, a21, b2) / d;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return false;
    eye[0] = x;
    eye[1] = y;
    eye[2] = z;
    return true;
}

void eyeAt(const ship::Face& face, const double eye[3], float out[3])
{
    double m[16];
    face.displayFrame(m);
    const double dx = eye[0] - m[3];
    const double dy = eye[1] - m[7];
    const double dz = eye[2] - m[11];
    for (int k = 0; k < 3; ++k)
        out[k] = float(m[k] * dx + m[4 + k] * dy + m[8 + k] * dz);
}

Painter::Painter(std::function<void(const QString&)> log) : m_log(std::move(log)) {}

Painter::~Painter()
{
    states().remove(this);
}

void Painter::turnOff(const QString& why)
{
    if (m_off)
        return;
    m_off = true;
    if (m_log)
        m_log(QStringLiteral("display drawing is off: %1").arg(why));
}

bool Painter::ready()
{
    QOpenGLContext* const ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return false;

    std::shared_ptr<State>& sp = states()[this];
    if (!sp)
        sp = std::make_shared<State>();
    if (ctx != m_context) {
        m_context = ctx;
        if (m_pictures)
            m_pictures->contextGone();
        sp = std::make_shared<State>();
        State& s = *sp;
        s.watch = std::make_shared<QObject>();
        QString why;
        if (!s.gl.resolve(ctx, &why)) {
            turnOff(why);
            return false;
        }
        s.panelProg = compileProgram(s.gl, kPanelVS, kPanelFS, {"a_at", "a_uv"}, &why);
        s.pieceProg = compileProgram(s.gl, kPieceVS, kPieceFS, {"a_at", "a_to", "a_across", "a_uv", "a_rgba"}, &why);
        if (!s.panelProg || !s.pieceProg) {
            if (s.panelProg)
                s.gl.DeleteProgram(s.panelProg);
            if (s.pieceProg)
                s.gl.DeleteProgram(s.pieceProg);
            s.panelProg = s.pieceProg = 0;
            turnOff(why);
            return false;
        }
        s.panelMvp = s.gl.GetUniformLocation(s.panelProg, "u_mvp");
        s.panelTex = s.gl.GetUniformLocation(s.panelProg, "u_tex");
        s.panelCut = s.gl.GetUniformLocation(s.panelProg, "u_cut");
        s.pieceMvp = s.gl.GetUniformLocation(s.pieceProg, "u_mvp");
        s.pieceViewport = s.gl.GetUniformLocation(s.pieceProg, "u_viewport");
        s.pieceMode = s.gl.GetUniformLocation(s.pieceProg, "u_mode");
        s.pieceTex = s.gl.GetUniformLocation(s.pieceProg, "u_tex");
        s.gl.GenVertexArrays(1, &s.vao);
        s.gl.GenBuffers(1, &s.vbo);
        QObject::connect(ctx, &QOpenGLContext::aboutToBeDestroyed, s.watch.get(), [this, ctx] {
            if (m_context == ctx) {
                m_context = nullptr;
                if (m_pictures)
                    m_pictures->contextGone();
                states().remove(this);
            }
        }, Qt::DirectConnection);

        m_pictures = std::make_unique<Pictures>(Uploads{
            [this](const QImage& image, uint32_t was) -> uint32_t {
                const auto it = states().constFind(this);
                if (it == states().constEnd() || !*it)
                    return 0;
                State& st = **it;
                GLuint tex = GLuint(was);
                if (!tex)
                    st.gl.GenTextures(1, &tex);
                uploadImage(st.gl, image, tex, true);
                return uint32_t(tex);
            },
            [this](uint32_t tex) {
                if (!tex)
                    return;
                const auto it = states().constFind(this);
                if (it != states().constEnd() && *it && (*it)->gl.DeleteTextures) {
                    GLuint id = GLuint(tex);
                    (*it)->gl.DeleteTextures(1, &id);
                }
            }});
    }

    State& s = *sp;
    if (m_pictures && !s.pendingDrop.isEmpty()) {
        const QVector<OsmDisplay> drop = std::move(s.pendingDrop);
        s.pendingDrop.clear();
        for (OsmDisplay d : drop)
            m_pictures->forget(d);
    }
    return !m_off;
}

void Painter::forget(OsmDisplay display)
{
    if (!m_pictures)
        return;
    if (m_context && QOpenGLContext::currentContext() == m_context) {
        m_pictures->forget(display);
    } else {
        std::shared_ptr<State>& sp = states()[this];
        if (!sp)
            sp = std::make_shared<State>();
        sp->pendingDrop.append(display);
    }
}

void Painter::drawAll(const QVector<Shown>& shown, const double pmv[16])
{
    if (m_off || shown.isEmpty() || !pmv)
        return;
    if (!ready())
        return;

    State& s = *states()[this];
    const GlProcs& gl = s.gl;
    drainErrors(gl);
    {
        const KeptGl kept(gl);

        GLint vp[4] = {0, 0, 1, 1};
        gl.GetIntegerv(GL_VIEWPORT, vp);
        const float vw = float(std::max(1, vp[2]));
        const float vh = float(std::max(1, vp[3]));

        double eye[3] = {};
        const bool hasEye = eyeOf(pmv, eye);

        // Sort displays nearest first and keep at most limits::kDisplaysAShip.
        struct Ranked
        {
            double dist;
            const Shown* shown;
        };
        QVector<Ranked> all;
        all.reserve(shown.size());
        for (const Shown& item : shown) {
            if (!item.face)
                continue;
            double middle[3] = {item.face->toShip[3], item.face->toShip[7], item.face->toShip[11]};
            if (item.hasPartTransform) {
                const float* m = item.partTransform;
                const double mx = middle[0], my = middle[1], mz = middle[2];
                middle[0] = double(m[0]) * mx + double(m[4]) * my + double(m[8]) * mz + double(m[12]);
                middle[1] = double(m[1]) * mx + double(m[5]) * my + double(m[9]) * mz + double(m[13]);
                middle[2] = double(m[2]) * mx + double(m[6]) * my + double(m[10]) * mz + double(m[14]);
            }
            const double d = hasEye
                ? std::sqrt((middle[0] - eye[0]) * (middle[0] - eye[0]) + (middle[1] - eye[1]) * (middle[1] - eye[1]) + (middle[2] - eye[2]) * (middle[2] - eye[2]))
                : farness(pmv, middle);
            all.append({d, &item});
        }
        std::stable_sort(all.begin(), all.end(), [](const Ranked& a, const Ranked& b) { return a.dist < b.dist; });
        if (all.size() > limits::kDisplaysAShip)
            all.resize(limits::kDisplaysAShip);

        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(GL_LEQUAL);
        gl.DepthMask(GL_FALSE);
        gl.Enable(GL_BLEND);
        gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindVertexArray(s.vao);
        gl.BindBuffer(GL_ARRAY_BUFFER, s.vbo);

        const auto drawPanels = [&](float cut) {
            gl.UseProgram(s.panelProg);
            gl.Uniform1i(s.panelTex, 0);
            gl.Uniform2f(s.panelCut, cut, 0.f);
            gl.Enable(GL_POLYGON_OFFSET_FILL);
            gl.PolygonOffset(-2.f, -8.f);
            gl.Disable(GL_CULL_FACE);
            gl.EnableVertexAttribArray(0);
            gl.EnableVertexAttribArray(1);
            gl.DisableVertexAttribArray(2);
            gl.DisableVertexAttribArray(3);
            gl.DisableVertexAttribArray(4);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(float) * 5, reinterpret_cast<const void*>(0));
            gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 5, reinterpret_cast<const void*>(sizeof(float) * 3));

            for (const Ranked& r : qAsConst(all)) {
                const Shown& item = *r.shown;
                if (!item.steps || item.hologram || (item.scene && item.scene->hasPanel()))
                    continue;
                const uint32_t tex = m_pictures->of(item);
                if (!tex)
                    continue;
                double pmvEff[16];
                if (item.hasPartTransform)
                    mulRowCol(pmv, item.partTransform, pmvEff);
                float mvp[16];
                mvpOf(item.hasPartTransform ? pmvEff : pmv, item.face->toShip, mvp);
                gl.UniformMatrix4fv(s.panelMvp, 1, GL_FALSE, mvp);
                gl.BindTexture(GL_TEXTURE_2D, GLuint(tex));

                const float hw = item.face->widthFt * 0.5f;
                const float hh = item.face->heightFt * 0.5f;
                const float quad[6 * 5] = {
                    -hw, -hh, 0.f, 0.f, 1.f,
                    hw,  -hh, 0.f, 1.f, 1.f,
                    hw,  hh,  0.f, 1.f, 0.f,
                    -hw, -hh, 0.f, 0.f, 1.f,
                    hw,  hh,  0.f, 1.f, 0.f,
                    -hw, hh,  0.f, 0.f, 0.f,
                };
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(sizeof(quad)), quad, GL_STREAM_DRAW);
                gl.DrawArrays(GL_TRIANGLES, 0, 6);
            }
        };

        // Pass 1: panels on faces.
        drawPanels(0.001f);

        // Pass 2: scenes, farthest display first, each scene's pieces in submission order.
        gl.Disable(GL_POLYGON_OFFSET_FILL);
        gl.Disable(GL_CULL_FACE);
        gl.UseProgram(s.pieceProg);
        gl.Uniform1i(s.pieceTex, 0);
        gl.Uniform2f(s.pieceViewport, vw, vh);
        gl.EnableVertexAttribArray(0);
        gl.EnableVertexAttribArray(1);
        gl.EnableVertexAttribArray(2);
        gl.EnableVertexAttribArray(3);
        gl.EnableVertexAttribArray(4);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, at)));
        gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, to)));
        gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, across)));
        gl.VertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, uv)));
        gl.VertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, rgba)));

        for (int i = all.size() - 1; i >= 0; --i) {
            const Shown& item = *all[i].shown;
            if (!item.scene || item.scene->pieces.isEmpty())
                continue;
            const QVector<Batch> batches = batchesOf(*item.scene, &m_letters);
            if (batches.isEmpty())
                continue;
            if (!m_letters.sheet().isNull() && m_letters.changed() != s.letterRev) {
                if (!s.letterTex)
                    gl.GenTextures(1, &s.letterTex);
                uploadImage(gl, m_letters.sheet(), s.letterTex, false);
                s.letterRev = m_letters.changed();
            }

            double pmvEff[16];
            if (item.hasPartTransform)
                mulRowCol(pmv, item.partTransform, pmvEff);
            double frame[16];
            item.face->displayFrame(frame);
            float mvp[16];
            mvpOf(item.hasPartTransform ? pmvEff : pmv, frame, mvp);
            gl.UniformMatrix4fv(s.pieceMvp, 1, GL_FALSE, mvp);

            for (const Batch& b : batches) {
                if (b.corners.isEmpty())
                    continue;
                int mode = 0;
                switch (b.kind) {
                case Piece::Lines:
                    mode = 0;
                    break;
                case Piece::Points:
                    mode = 1;
                    break;
                case Piece::Mesh:
                    mode = 2;
                    break;
                case Piece::Text:
                    if (!s.letterTex)
                        continue;
                    mode = 3;
                    gl.BindTexture(GL_TEXTURE_2D, s.letterTex);
                    break;
                case Piece::Panel: {
                    const uint32_t tex = m_pictures->of(item);
                    if (!tex)
                        continue;
                    mode = 4;
                    gl.BindTexture(GL_TEXTURE_2D, GLuint(tex));
                    break;
                }
                }
                gl.Uniform1i(s.pieceMode, mode);
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.corners.size()) * GLsizeiptr(sizeof(Corner)), b.corners.constData(), GL_STREAM_DRAW);
                gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(b.corners.size()));
            }
        }

        // Pass 3: the depth of the panels alone, where they are more than half opaque. The game draws see-through faces after this, and the
        // picture painted on one would show over its panel. Not before pass 2: a panel would hide its own display's scene.
        gl.DepthMask(GL_TRUE);
        gl.BlendFuncSeparate(GL_ZERO, GL_ONE, GL_ZERO, GL_ONE);
        drawPanels(0.5f);
    }

    if (const GLenum err = drainErrors(gl))
        turnOff(QStringLiteral("graphics error 0x%1").arg(err, 0, 16));
}

void Painter::drawShipScenes(const QVector<const Scene*>& scenes, const double pmv[16])
{
    if (m_off || scenes.isEmpty() || !pmv)
        return;
    bool any = false;
    for (const Scene* sc : scenes)
        if (sc && !sc->pieces.isEmpty()) {
            any = true;
            break;
        }
    if (!any || !ready())
        return;

    State& s = *states()[this];
    const GlProcs& gl = s.gl;
    drainErrors(gl);
    {
        const KeptGl kept(gl);

        GLint vp[4] = {0, 0, 1, 1};
        gl.GetIntegerv(GL_VIEWPORT, vp);
        const float vw = float(std::max(1, vp[2]));
        const float vh = float(std::max(1, vp[3]));

        static const double kIdentity[16] = {
            1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0,
        };
        float mvp[16];
        mvpOf(pmv, kIdentity, mvp);

        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(GL_LEQUAL);
        gl.DepthMask(GL_FALSE);
        gl.Enable(GL_BLEND);
        gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        gl.Disable(GL_POLYGON_OFFSET_FILL);
        gl.Disable(GL_CULL_FACE);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindVertexArray(s.vao);
        gl.BindBuffer(GL_ARRAY_BUFFER, s.vbo);
        gl.UseProgram(s.pieceProg);
        gl.Uniform1i(s.pieceTex, 0);
        gl.Uniform2f(s.pieceViewport, vw, vh);
        gl.UniformMatrix4fv(s.pieceMvp, 1, GL_FALSE, mvp);
        gl.EnableVertexAttribArray(0);
        gl.EnableVertexAttribArray(1);
        gl.EnableVertexAttribArray(2);
        gl.EnableVertexAttribArray(3);
        gl.EnableVertexAttribArray(4);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, at)));
        gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, to)));
        gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, across)));
        gl.VertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, uv)));
        gl.VertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Corner), reinterpret_cast<const void*>(offsetof(Corner, rgba)));

        for (const Scene* sc : scenes) {
            if (!sc || sc->pieces.isEmpty())
                continue;
            const QVector<Batch> batches = batchesOf(*sc, &m_letters);
            if (batches.isEmpty())
                continue;
            if (!m_letters.sheet().isNull() && m_letters.changed() != s.letterRev) {
                if (!s.letterTex)
                    gl.GenTextures(1, &s.letterTex);
                uploadImage(gl, m_letters.sheet(), s.letterTex, false);
                s.letterRev = m_letters.changed();
            }
            for (const Batch& b : batches) {
                if (b.corners.isEmpty())
                    continue;
                int mode = 0;
                switch (b.kind) {
                case Piece::Lines:
                    mode = 0;
                    break;
                case Piece::Points:
                    mode = 1;
                    break;
                case Piece::Mesh:
                    mode = 2;
                    break;
                case Piece::Text:
                    if (!s.letterTex)
                        continue;
                    mode = 3;
                    gl.BindTexture(GL_TEXTURE_2D, s.letterTex);
                    break;
                case Piece::Panel:
                    continue;
                }
                gl.Uniform1i(s.pieceMode, mode);
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.corners.size()) * GLsizeiptr(sizeof(Corner)), b.corners.constData(), GL_STREAM_DRAW);
                gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(b.corners.size()));
            }
        }
    }

    if (const GLenum err = drainErrors(gl))
        turnOff(QStringLiteral("graphics error 0x%1").arg(err, 0, 16));
}

} // namespace draw
