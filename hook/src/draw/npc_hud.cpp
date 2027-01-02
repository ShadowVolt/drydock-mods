// SPDX-License-Identifier: MIT
#include "npc_hud.h"

#include "draw/scene.h"

#include <QMutexLocker>
#include <QObject>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <qopengl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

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
#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA 0x80CB
#endif
#ifndef GL_BLEND_DST_ALPHA
#define GL_BLEND_DST_ALPHA 0x80CA
#endif
#ifndef GL_COLOR_WRITEMASK
#define GL_COLOR_WRITEMASK 0x0C23
#endif
#ifndef GL_POLYGON_OFFSET_FILL
#define GL_POLYGON_OFFSET_FILL 0x8037
#endif

namespace draw {

namespace {

#define OSM_HUD_GL_PROCS(F) \
    F(void, ActiveTexture, (GLenum)) \
    F(void, AttachShader, (GLuint, GLuint)) \
    F(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, BindBuffer, (GLenum, GLuint)) \
    F(void, BindTexture, (GLenum, GLuint)) \
    F(void, BindVertexArray, (GLuint)) \
    F(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    F(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    F(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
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
    F(void, GetBooleanv, (GLenum, GLboolean*)) \
    F(GLenum, GetError, ()) \
    F(void, GetIntegerv, (GLenum, GLint*)) \
    F(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    F(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    F(GLint, GetUniformLocation, (GLuint, const char*)) \
    F(GLboolean, IsEnabled, (GLenum)) \
    F(void, LinkProgram, (GLuint)) \
    F(void, PixelStorei, (GLenum, GLint)) \
    F(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    F(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    F(void, TexParameteri, (GLenum, GLenum, GLint)) \
    F(void, Uniform1i, (GLint, GLint)) \
    F(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    F(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    F(void, UseProgram, (GLuint)) \
    F(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

struct HudGlProcs
{
#define OSM_HUD_GL_FIELD(ret, name, args) ret(APIENTRY* name) args = nullptr;
    OSM_HUD_GL_PROCS(OSM_HUD_GL_FIELD)
#undef OSM_HUD_GL_FIELD

    bool resolve(QOpenGLContext* ctx)
    {
        if (!ctx || ctx->isOpenGLES() || ctx->format().version() < qMakePair(3, 2))
            return false;
#define OSM_HUD_GL_LOAD(ret, name, args)                                                       \
    name = reinterpret_cast<ret(APIENTRY*) args>(ctx->getProcAddress("gl" #name));             \
    if (!name)                                                                                 \
        return false;
        OSM_HUD_GL_PROCS(OSM_HUD_GL_LOAD)
#undef OSM_HUD_GL_LOAD
        return true;
    }
};

const char* const kBubbleVS = R"(#version 150
uniform mat4 u_mvp;
uniform vec2 u_viewport;
in vec3 a_at;
in vec2 a_offset;
in vec2 a_uv;
in vec4 a_rgba;
out vec2 v_uv;
out vec4 v_rgba;
void main()
{
    v_uv = a_uv;
    v_rgba = a_rgba;
    vec4 clip = u_mvp * vec4(a_at, 1.0);
    if (clip.w <= 0.001) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec2 pxToNdc = 2.0 / max(u_viewport, vec2(1.0));
    clip.x += a_offset.x * pxToNdc.x * clip.w;
    clip.y -= a_offset.y * pxToNdc.y * clip.w;
    gl_Position = clip;
}
)";

const char* const kBubbleFS = R"(#version 150
uniform sampler2D u_tex;
uniform int u_mode;
in vec2 v_uv;
in vec4 v_rgba;
out vec4 o_color;
void main()
{
    if (u_mode == 1) {
        float a = texture(u_tex, v_uv).a;
        if (a <= 0.01)
            discard;
        o_color = vec4(v_rgba.rgb, v_rgba.a * a);
    } else {
        o_color = v_rgba;
    }
}
)";

const char* const kHudVS = R"(#version 150
uniform vec2 u_viewport;
in vec2 a_px;
in vec2 a_uv;
in vec4 a_rgba;
out vec2 v_uv;
out vec4 v_rgba;
void main()
{
    v_uv = a_uv;
    v_rgba = a_rgba;
    vec2 vp = max(u_viewport, vec2(1.0));
    vec2 ndc = vec2(a_px.x / vp.x * 2.0 - 1.0, 1.0 - a_px.y / vp.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)";

const char* const kHudFS = R"(#version 150
uniform sampler2D u_tex;
uniform int u_mode;
in vec2 v_uv;
in vec4 v_rgba;
out vec4 o_color;
void main()
{
    if (u_mode == 1) {
        float a = texture(u_tex, v_uv).a;
        if (a <= 0.01)
            discard;
        o_color = vec4(v_rgba.rgb, v_rgba.a * a);
    } else {
        o_color = v_rgba;
    }
}
)";

struct BubbleVertex
{
    float at[3];
    float offset[2];
    float uv[2];
    float rgba[4];
};

struct HudVertex
{
    float px[2];
    float uv[2];
    float rgba[4];
};

class KeptGl
{
public:
    explicit KeptGl(const HudGlProcs& gl) : m_gl(gl)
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
        gl.GetBooleanv(GL_COLOR_WRITEMASK, m_colorMask);
    }

    ~KeptGl()
    {
        m_gl.ColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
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
    const HudGlProcs& m_gl;
    GLint m_program = 0, m_vao = 0, m_vbo = 0, m_pbo = 0, m_unit = 0, m_tex = 0;
    GLint m_unpack[4] = {};
    GLint m_depthFunc = 0, m_depthMask = 0;
    GLint m_blendSrcRgb = 0, m_blendDstRgb = 0, m_blendSrcAlpha = 0, m_blendDstAlpha = 0;
    GLboolean m_on[4] = {};
    GLboolean m_colorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
};

GLuint compileProgram(const HudGlProcs& gl, const char* vs, const char* fs, std::initializer_list<const char*> attribs)
{
    const auto compile = [&](GLenum type, const char* src) -> GLuint {
        const GLuint s = gl.CreateShader(type);
        if (!s)
            return 0;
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
        return 0;
    }
    const GLuint prog = gl.CreateProgram();
    if (!prog) {
        gl.DeleteShader(v);
        gl.DeleteShader(f);
        return 0;
    }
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
        return 0;
    }
    return prog;
}

void uploadAtlas(const HudGlProcs& gl, const QImage& img, GLuint tex)
{
    const QImage rgba = img.format() == QImage::Format_RGBA8888 ? img : img.convertToFormat(QImage::Format_RGBA8888);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, rgba.bytesPerLine() / 4);
    gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

QString readFixedUtf8(const char* src, size_t maxBytes)
{
    if (!src || maxBytes == 0)
        return QString();
    size_t n = strnlen(src, maxBytes);
    if (n > 0 && n == maxBytes && (uint8_t(src[n - 1]) & 0x80u) != 0u) {
        size_t i = n;
        while (i > 0 && (uint8_t(src[i - 1]) & 0xc0u) == 0x80u)
            --i;
        if (i > 0) {
            const uint8_t lead = uint8_t(src[i - 1]);
            size_t need = 1u;
            if ((lead & 0xe0u) == 0xc0u) need = 2u;
            else if ((lead & 0xf0u) == 0xe0u) need = 3u;
            else if ((lead & 0xf8u) == 0xf0u) need = 4u;
            if (i - 1u + need > maxBytes)
                n = i - 1u;
        }
    }
    return QString::fromUtf8(src, int(n)).trimmed();
}

bool finiteVec3(const float v[3])
{
    return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

double monotonicNowSec()
{
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

float measureTextPx(const QString& text, float fontPx, bool bold, Letters* letters)
{
    if (!letters || text.isEmpty() || !(fontPx > 0.f))
        return 0.f;
    float w = 0.f;
    const QVector<uint> cps = text.toUcs4();
    for (uint cp : cps)
        w += letters->of(cp, bold).forward * fontPx;
    return w;
}

QVector<QString> wrapTextPx(const QString& text, float fontPx, bool bold, float maxWidthPx, int maxLines, Letters* letters)
{
    QVector<QString> lines;
    if (text.isEmpty() || maxLines <= 0)
        return lines;
    const QStringList paragraphs = text.split(QLatin1Char('\n'));
    for (const QString& para : paragraphs) {
        if (lines.size() >= maxLines)
            break;
        const QString trimmed = para.trimmed();
        if (trimmed.isEmpty()) {
            lines.append(QString());
            continue;
        }
        const QStringList words = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString cur;
        for (const QString& word : words) {
            const QString candidate = cur.isEmpty() ? word : (cur + QLatin1Char(' ') + word);
            if (!cur.isEmpty() && measureTextPx(candidate, fontPx, bold, letters) > maxWidthPx) {
                lines.append(cur);
                if (lines.size() >= maxLines)
                    return lines;
                cur = word;
            } else {
                cur = candidate;
            }
        }
        if (!cur.isEmpty() && lines.size() < maxLines)
            lines.append(cur);
    }
    return lines;
}

void pushHudQuad(QVector<HudVertex>& out, float x0, float y0, float x1, float y1,
                 float u0, float v0, float u1, float v1, const float rgba[4])
{
    const HudVertex a = {{x0, y0}, {u0, v0}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const HudVertex b = {{x1, y0}, {u1, v0}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const HudVertex c = {{x1, y1}, {u1, v1}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const HudVertex d = {{x0, y1}, {u0, v1}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    out << a << b << c << a << c << d;
}

void pushHudRectBorder(QVector<HudVertex>& out, float x, float y, float w, float h, float t, const float rgba[4])
{
    pushHudQuad(out, x, y, x + w, y + t, 0.f, 0.f, 1.f, 1.f, rgba);
    pushHudQuad(out, x, y + h - t, x + w, y + h, 0.f, 0.f, 1.f, 1.f, rgba);
    pushHudQuad(out, x, y + t, x + t, y + h - t, 0.f, 0.f, 1.f, 1.f, rgba);
    pushHudQuad(out, x + w - t, y + t, x + w, y + h - t, 0.f, 0.f, 1.f, 1.f, rgba);
}

void pushHudText(QVector<HudVertex>& out, const QString& text, float x, float baselineY, float fontPx,
                 bool bold, const float rgba[4], Letters* letters)
{
    if (!letters || text.isEmpty() || !(fontPx > 0.f))
        return;
    float penX = x;
    const QVector<uint> cps = text.toUcs4();
    for (uint cp : cps) {
        const Letters::Letter g = letters->of(cp, bold);
        if (g.uv[2] > g.uv[0] && g.uv[3] > g.uv[1]) {
            // g.box is [left, top, right, bottom] relative to baseline, y up.
            const float x0 = penX + g.box[0] * fontPx;
            const float y0 = baselineY - g.box[1] * fontPx;
            const float x1 = penX + g.box[2] * fontPx;
            const float y1 = baselineY - g.box[3] * fontPx;
            pushHudQuad(out, x0, y0, x1, y1, g.uv[0], g.uv[1], g.uv[2], g.uv[3], rgba);
        }
        penX += g.forward * fontPx;
    }
}

void pushBubbleQuad(QVector<BubbleVertex>& out, const float at[3], float ox0, float oy0, float ox1, float oy1,
                    float u0, float v0, float u1, float v1, const float rgba[4])
{
    const BubbleVertex a = {{at[0], at[1], at[2]}, {ox0, oy0}, {u0, v0}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const BubbleVertex b = {{at[0], at[1], at[2]}, {ox1, oy0}, {u1, v0}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const BubbleVertex c = {{at[0], at[1], at[2]}, {ox1, oy1}, {u1, v1}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    const BubbleVertex d = {{at[0], at[1], at[2]}, {ox0, oy1}, {u0, v1}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
    out << a << b << c << a << c << d;
}

void pushBubbleText(QVector<BubbleVertex>& out, const float at[3], const QString& text, float leftOx, float baselineOy,
                    float fontPx, bool bold, const float rgba[4], Letters* letters)
{
    if (!letters || text.isEmpty() || !(fontPx > 0.f))
        return;
    float penX = leftOx;
    const QVector<uint> cps = text.toUcs4();
    for (uint cp : cps) {
        const Letters::Letter g = letters->of(cp, bold);
        if (g.uv[2] > g.uv[0] && g.uv[3] > g.uv[1]) {
            const float x0 = penX + g.box[0] * fontPx;
            const float y0 = baselineOy - g.box[1] * fontPx;
            const float x1 = penX + g.box[2] * fontPx;
            const float y1 = baselineOy - g.box[3] * fontPx;
            pushBubbleQuad(out, at, x0, y0, x1, y1, g.uv[0], g.uv[1], g.uv[2], g.uv[3], rgba);
        }
        penX += g.forward * fontPx;
    }
}

void bubbleColorsForStyle(uint32_t style, float bgOut[4], float borderOut[4], float textOut[4])
{
    if (style == 1u) {
        // Alert / urgent bubble.
        bgOut[0] = 0.14f; bgOut[1] = 0.08f; bgOut[2] = 0.05f; bgOut[3] = 0.86f;
        borderOut[0] = 0.96f; borderOut[1] = 0.62f; borderOut[2] = 0.22f; borderOut[3] = 0.92f;
        textOut[0] = 1.0f; textOut[1] = 0.95f; textOut[2] = 0.86f; textOut[3] = 0.98f;
    } else if (style == 2u) {
        // Quiet / whisper bubble.
        bgOut[0] = 0.06f; bgOut[1] = 0.09f; bgOut[2] = 0.12f; bgOut[3] = 0.62f;
        borderOut[0] = 0.45f; borderOut[1] = 0.56f; borderOut[2] = 0.66f; borderOut[3] = 0.55f;
        textOut[0] = 0.82f; textOut[1] = 0.88f; textOut[2] = 0.94f; textOut[3] = 0.85f;
    } else if (style == 3u) {
        // Comms / radio bubble.
        bgOut[0] = 0.04f; bgOut[1] = 0.11f; bgOut[2] = 0.15f; bgOut[3] = 0.84f;
        borderOut[0] = 0.30f; borderOut[1] = 0.82f; borderOut[2] = 0.92f; borderOut[3] = 0.90f;
        textOut[0] = 0.86f; textOut[1] = 0.97f; textOut[2] = 1.0f; textOut[3] = 0.96f;
    } else {
        // Default neutral diegetic slate bubble.
        bgOut[0] = 0.06f; bgOut[1] = 0.09f; bgOut[2] = 0.13f; bgOut[3] = 0.82f;
        borderOut[0] = 0.46f; borderOut[1] = 0.72f; borderOut[2] = 0.84f; borderOut[3] = 0.75f;
        textOut[0] = 0.94f; textOut[1] = 0.97f; textOut[2] = 1.0f; textOut[3] = 0.96f;
    }
}

void scaleAlpha(float rgba[4], float factor)
{
    rgba[3] *= factor;
}

} // namespace

struct NpcHud::GlState
{
    QOpenGLContext* context = nullptr;
    HudGlProcs gl;
    GLuint bubbleProg = 0;
    GLuint hudProg = 0;
    GLint bubbleMvp = -1;
    GLint bubbleViewport = -1;
    GLint bubbleTex = -1;
    GLint bubbleMode = -1;
    GLint hudViewport = -1;
    GLint hudTex = -1;
    GLint hudMode = -1;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint letterTex = 0;
    int letterRev = -1;
    Letters letters;
    std::shared_ptr<QObject> watch;

    void resetHandlesOnly()
    {
        context = nullptr;
        bubbleProg = 0;
        hudProg = 0;
        bubbleMvp = bubbleViewport = bubbleTex = bubbleMode = -1;
        hudViewport = hudTex = hudMode = -1;
        vao = 0;
        vbo = 0;
        letterTex = 0;
        letterRev = -1;
        watch.reset();
    }

    void destroyIfCurrent()
    {
        if (context && QOpenGLContext::currentContext() == context) {
            if (letterTex) gl.DeleteTextures(1, &letterTex);
            if (vbo) gl.DeleteBuffers(1, &vbo);
            if (vao) gl.DeleteVertexArrays(1, &vao);
            if (bubbleProg) gl.DeleteProgram(bubbleProg);
            if (hudProg) gl.DeleteProgram(hudProg);
        }
        resetHandlesOnly();
    }
};

NpcHud::NpcHud() : m_clock(&monotonicNowSec) {}

NpcHud::~NpcHud()
{
    if (m_gl)
        m_gl->destroyIfCurrent();
}

double NpcHud::nowLocked() const
{
    return m_clock ? m_clock() : monotonicNowSec();
}

void NpcHud::pruneExpiredLocked(double nowSec)
{
    m_bubbles.erase(
        std::remove_if(m_bubbles.begin(), m_bubbles.end(),
                       [nowSec](const BubbleEntry& b) { return nowSec >= b.expiresAt; }),
        m_bubbles.end());
}

void NpcHud::enforceRoomCapLocked(const QString& roomKey)
{
    int roomCount = 0;
    for (const BubbleEntry& b : qAsConst(m_bubbles)) {
        if (b.roomKey == roomKey)
            ++roomCount;
    }
    while (roomCount >= int(kDefaultMaxBubblesPerRoom)) {
        int oldestIdx = -1;
        double oldestTime = 0.0;
        for (int i = 0; i < m_bubbles.size(); ++i) {
            if (m_bubbles[i].roomKey != roomKey)
                continue;
            if (oldestIdx < 0 || m_bubbles[i].createdAt < oldestTime) {
                oldestIdx = i;
                oldestTime = m_bubbles[i].createdAt;
            }
        }
        if (oldestIdx < 0)
            break;
        m_bubbles.removeAt(oldestIdx);
        --roomCount;
    }
    while (m_bubbles.size() >= int(kMaxTotalBubbles)) {
        int oldestIdx = 0;
        for (int i = 1; i < m_bubbles.size(); ++i) {
            if (m_bubbles[i].createdAt < m_bubbles[oldestIdx].createdAt)
                oldestIdx = i;
        }
        m_bubbles.removeAt(oldestIdx);
    }
}

uint32_t NpcHud::speechBubble(const QString& modId, uint32_t actorId, const QString& text, float durationS, uint32_t style)
{
    const QString cleaned = text.trimmed();
    if (cleaned.isEmpty())
        return 0u;
    const float clampedDur = (std::isfinite(durationS) && durationS > 0.f)
                                 ? std::clamp(durationS, kMinBubbleDurationS, kMaxBubbleDurationS)
                                 : kDefaultBubbleDurationS;

    QMutexLocker locker(&m_lock);
    const double now = nowLocked();
    pruneExpiredLocked(now);

    Anchor anchor;
    const auto modAnchors = m_anchors.constFind(modId);
    if (modAnchors != m_anchors.constEnd() && modAnchors->contains(actorId)) {
        anchor = modAnchors->value(actorId);
    } else if (!modId.isEmpty()) {
        const auto fallbackAnchors = m_anchors.constFind(QString());
        if (fallbackAnchors != m_anchors.constEnd())
            anchor = fallbackAnchors->value(actorId);
    }
    const QString roomKey = !anchor.roomKey.isEmpty() ? anchor.roomKey : m_currentRoomKey;

    // Replace existing bubble owned by the same (modId, actorId) without consuming a second room slot.
    for (int i = 0; i < m_bubbles.size(); ++i) {
        if (m_bubbles[i].modId == modId && m_bubbles[i].actorId == actorId) {
            m_bubbles.removeAt(i);
            break;
        }
    }

    enforceRoomCapLocked(roomKey);

    BubbleEntry entry;
    entry.id = m_nextBubbleId++;
    if (m_nextBubbleId == 0u)
        m_nextBubbleId = 1u;
    entry.modId = modId;
    entry.actorId = actorId;
    entry.text = cleaned;
    entry.roomKey = roomKey;
    entry.createdAt = now;
    entry.expiresAt = now + double(clampedDur);
    entry.style = style;
    entry.hasPos = anchor.hasPos;
    if (anchor.hasPos)
        std::copy_n(anchor.pos, 3, entry.pos);

    m_bubbles.append(entry);
    return entry.id;
}

void NpcHud::setPrompt(const QString& modId, uint32_t actorId, const QString& keyLabel, const QString& text)
{
    QMutexLocker locker(&m_lock);
    if (actorId == 0u) {
        if (m_hasPrompt && m_prompt.modId == modId) {
            m_hasPrompt = false;
            m_prompt = {};
        }
        return;
    }
    m_hasPrompt = true;
    m_prompt.modId = modId;
    m_prompt.actorId = actorId;
    m_prompt.keyLabel = keyLabel.trimmed().isEmpty() ? QStringLiteral("E") : keyLabel.trimmed();
    m_prompt.text = text.trimmed();
}

uint32_t NpcHud::openCard(const QString& modId, const OsmDialogueCard* card)
{
    if (!card || card->size < sizeof(uint32_t))
        return 0u;
    OsmDialogueCard safe = {};
    const size_t copyBytes = std::min<size_t>(size_t(card->size), sizeof(safe));
    std::memcpy(&safe, card, copyBytes);

    const QString speaker = readFixedUtf8(safe.speaker, sizeof(safe.speaker));
    const QString subtitle = readFixedUtf8(safe.subtitle, sizeof(safe.subtitle));
    const QString body = readFixedUtf8(safe.body, sizeof(safe.body));
    if (safe.actor_id == 0u && speaker.isEmpty() && body.isEmpty())
        return 0u;

    QMutexLocker locker(&m_lock);
    CardEntry entry;
    if (uint32_t(m_nextCardId) == 0u)
        ++m_nextCardId;
    entry.cardId = m_nextCardId++;
    entry.modId = modId;
    entry.actorId = safe.actor_id;
    entry.speaker = speaker;
    entry.subtitle = subtitle;
    entry.body = body;
    entry.choiceCount = std::min<uint32_t>(safe.choice_count, 4u);
    for (uint32_t i = 0; i < entry.choiceCount; ++i)
        entry.choices[i] = readFixedUtf8(safe.choices[i], sizeof(safe.choices[i]));
    entry.flags = safe.flags;

    const auto findAnchor = [&](const QString& owner, uint32_t id) -> Anchor {
        const auto modAnchors = m_anchors.constFind(owner);
        if (modAnchors != m_anchors.constEnd() && modAnchors->contains(id))
            return modAnchors->value(id);
        if (!owner.isEmpty()) {
            const auto fallbackAnchors = m_anchors.constFind(QString());
            if (fallbackAnchors != m_anchors.constEnd())
                return fallbackAnchors->value(id);
        }
        return {};
    };
    const Anchor anchor = findAnchor(modId, entry.actorId);
    if (anchor.hasPos) {
        entry.hasAnchor = true;
        std::copy_n(anchor.pos, 3, entry.anchorPos);
    }

    m_hasCard = true;
    m_card = entry;
    return uint32_t(entry.cardId);
}

void NpcHud::closeCard(const QString& modId)
{
    QMutexLocker locker(&m_lock);
    if (m_hasCard && m_card.modId == modId) {
        m_hasCard = false;
        m_card = {};
    }
}

void NpcHud::dismissCard()
{
    QMutexLocker locker(&m_lock);
    m_hasCard = false;
    m_card = {};
}

bool NpcHud::dismissCardIfId(uint64_t cardId, QString* outOwnerMod)
{
    if (outOwnerMod)
        outOwnerMod->clear();
    if (cardId == 0u)
        return false;
    QMutexLocker locker(&m_lock);
    if (!m_hasCard || m_card.cardId != cardId)
        return false;
    if (outOwnerMod)
        *outOwnerMod = m_card.modId;
    m_hasCard = false;
    m_card = {};
    return true;
}

bool NpcHud::hasActiveCard() const
{
    QMutexLocker locker(&m_lock);
    return m_hasCard;
}

uint32_t NpcHud::activePromptActor() const
{
    QMutexLocker locker(&m_lock);
    return m_hasPrompt ? m_prompt.actorId : 0u;
}

bool NpcHud::hasActivePrompt() const
{
    QMutexLocker locker(&m_lock);
    return m_hasPrompt;
}

NpcHud::PromptEntry NpcHud::activePrompt() const
{
    QMutexLocker locker(&m_lock);
    return m_hasPrompt ? m_prompt : PromptEntry{};
}

NpcHud::CardEntry NpcHud::activeCard() const
{
    QMutexLocker locker(&m_lock);
    return m_hasCard ? m_card : CardEntry{};
}

uint32_t NpcHud::activeCardActor() const
{
    QMutexLocker locker(&m_lock);
    return m_hasCard ? m_card.actorId : 0u;
}

QVector<NpcHud::BubbleEntry> NpcHud::liveBubbles(double nowSec) const
{
    QMutexLocker locker(&m_lock);
    const double now = nowSec >= 0.0 ? nowSec : nowLocked();
    QVector<BubbleEntry> out;
    out.reserve(m_bubbles.size());
    for (const BubbleEntry& b : qAsConst(m_bubbles)) {
        if (now < b.expiresAt)
            out.append(b);
    }
    return out;
}

void NpcHud::pruneExpired(double nowSec)
{
    QMutexLocker locker(&m_lock);
    pruneExpiredLocked(nowSec >= 0.0 ? nowSec : nowLocked());
}

void NpcHud::stopMod(const QString& modId)
{
    QMutexLocker locker(&m_lock);
    if (m_hasPrompt && m_prompt.modId == modId) {
        m_hasPrompt = false;
        m_prompt = {};
    }
    if (m_hasCard && m_card.modId == modId) {
        m_hasCard = false;
        m_card = {};
    }
    m_anchors.remove(modId);
    m_bubbles.erase(
        std::remove_if(m_bubbles.begin(), m_bubbles.end(),
                       [&modId](const BubbleEntry& b) { return b.modId == modId; }),
        m_bubbles.end());
}

void NpcHud::clearForMod(const QString& modId)
{
    stopMod(modId);
}

void NpcHud::setClock(std::function<double()> nowSec)
{
    QMutexLocker locker(&m_lock);
    m_clock = nowSec ? std::move(nowSec) : std::function<double()>(&monotonicNowSec);
}

void NpcHud::setActorAnchor(uint32_t actorId, const float pos[3], const QString& roomKey)
{
    setActorAnchorForMod(QString(), actorId, pos, roomKey);
}

void NpcHud::setActorAnchorForMod(const QString& modId, uint32_t actorId, const float pos[3], const QString& roomKey)
{
    QMutexLocker locker(&m_lock);
    Anchor a;
    if (finiteVec3(pos)) {
        a.hasPos = true;
        std::copy_n(pos, 3, a.pos);
    }
    a.roomKey = roomKey;
    m_anchors[modId].insert(actorId, a);

    const auto ownerMatches = [&](const QString& owner) {
        if (owner == modId)
            return true;
        if (!modId.isEmpty())
            return false;
        const auto scoped = m_anchors.constFind(owner);
        return scoped == m_anchors.constEnd() || !scoped->contains(actorId);
    };
    if (m_hasCard && m_card.actorId == actorId && ownerMatches(m_card.modId) && a.hasPos) {
        m_card.hasAnchor = true;
        std::copy_n(a.pos, 3, m_card.anchorPos);
    }
    for (BubbleEntry& b : m_bubbles) {
        if (b.actorId == actorId && ownerMatches(b.modId)) {
            if (a.hasPos) {
                b.hasPos = true;
                std::copy_n(a.pos, 3, b.pos);
            }
            if (!roomKey.isEmpty())
                b.roomKey = roomKey;
        }
    }
}

void NpcHud::clearActorAnchor(uint32_t actorId)
{
    clearActorAnchorForMod(QString(), actorId);
}

void NpcHud::clearActorAnchorForMod(const QString& modId, uint32_t actorId)
{
    QMutexLocker locker(&m_lock);
    const auto it = m_anchors.find(modId);
    if (it == m_anchors.end())
        return;
    it->remove(actorId);
    if (it->isEmpty())
        m_anchors.erase(it);
}

void NpcHud::keepAnchorsForMod(const QString& modId, const QString& roomKey, const QSet<uint32_t>& actorIds)
{
    QMutexLocker locker(&m_lock);
    const auto mine = m_anchors.find(modId);
    if (mine == m_anchors.end())
        return;
    QSet<uint32_t> gone;
    for (auto it = mine->begin(); it != mine->end();) {
        if (it->roomKey == roomKey && !actorIds.contains(it.key())) {
            gone.insert(it.key());
            it = mine->erase(it);
        } else {
            ++it;
        }
    }
    if (mine->isEmpty())
        m_anchors.erase(mine);
    if (gone.isEmpty())
        return;
    m_bubbles.erase(std::remove_if(m_bubbles.begin(), m_bubbles.end(), [&](const BubbleEntry& b) {
        return b.modId == modId && gone.contains(b.actorId);
    }), m_bubbles.end());
    if (m_hasPrompt && m_prompt.modId == modId && gone.contains(m_prompt.actorId)) {
        m_hasPrompt = false;
        m_prompt = {};
    }
}

void NpcHud::syncAnchorsForMod(const QString& modId, const QString& roomKey, const AnchorUpdate* list, size_t count)
{
    QMutexLocker locker(&m_lock);
    QSet<uint32_t> seen;
    if (list && count > 0u) {
        auto& mine = m_anchors[modId];
        const int cap = count > size_t(std::numeric_limits<int>::max())
                            ? std::numeric_limits<int>::max()
                            : int(count);
        seen.reserve(cap);
        for (size_t i = 0; i < count; ++i) {
            const AnchorUpdate& u = list[i];
            Anchor a;
            if (finiteVec3(u.pos)) {
                a.hasPos = true;
                std::copy_n(u.pos, 3, a.pos);
            }
            a.roomKey = roomKey;
            mine.insert(u.actorId, a);
            seen.insert(u.actorId);
        }
    }

    auto mine = m_anchors.find(modId);
    if (mine == m_anchors.end())
        return;

    QSet<uint32_t> gone;
    for (auto it = mine->begin(); it != mine->end();) {
        if (it->roomKey == roomKey && !seen.contains(it.key())) {
            gone.insert(it.key());
            it = mine->erase(it);
        } else {
            ++it;
        }
    }
    if (mine->isEmpty()) {
        m_anchors.erase(mine);
        mine = m_anchors.end();
    }

    const auto ownerMatches = [&](const QString& owner, uint32_t actorId) {
        if (owner == modId)
            return true;
        if (!modId.isEmpty())
            return false;
        const auto scoped = m_anchors.constFind(owner);
        return scoped == m_anchors.constEnd() || !scoped->contains(actorId);
    };

    if (!seen.isEmpty() && mine != m_anchors.end()) {
        if (m_hasCard && seen.contains(m_card.actorId) && ownerMatches(m_card.modId, m_card.actorId)) {
            const auto it = mine->constFind(m_card.actorId);
            if (it != mine->constEnd() && it->hasPos) {
                m_card.hasAnchor = true;
                std::copy_n(it->pos, 3, m_card.anchorPos);
            }
        }
    }

    if (!m_bubbles.isEmpty()) {
        if (!gone.isEmpty()) {
            m_bubbles.erase(std::remove_if(m_bubbles.begin(), m_bubbles.end(), [&](const BubbleEntry& b) {
                return b.modId == modId && gone.contains(b.actorId);
            }), m_bubbles.end());
        }
        if (!seen.isEmpty() && mine != m_anchors.end()) {
            for (BubbleEntry& b : m_bubbles) {
                if (seen.contains(b.actorId) && ownerMatches(b.modId, b.actorId)) {
                    const auto it = mine->constFind(b.actorId);
                    if (it != mine->constEnd()) {
                        if (it->hasPos) {
                            b.hasPos = true;
                            std::copy_n(it->pos, 3, b.pos);
                        }
                        if (!roomKey.isEmpty())
                            b.roomKey = roomKey;
                    }
                }
            }
        }
    }

    if (!gone.isEmpty() && m_hasPrompt && m_prompt.modId == modId && gone.contains(m_prompt.actorId)) {
        m_hasPrompt = false;
        m_prompt = {};
    }
}

bool NpcHud::showsInFrame(const QString& roomKey, const QString& cameraKey)
{
    return roomKey.isEmpty() || cameraKey.isEmpty() || roomKey == cameraKey;
}

void NpcHud::setCameraFrame(const double vpColMajor[16], const float eye[3], const QString& roomKey)
{
    QMutexLocker locker(&m_lock);
    bool valid = vpColMajor != nullptr && finiteVec3(eye);
    if (valid) {
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(vpColMajor[i])) {
                valid = false;
                break;
            }
        }
    }
    if (valid) {
        m_hasCamera = true;
        std::copy_n(vpColMajor, 16, m_cameraVp);
        std::copy_n(eye, 3, m_cameraEye);
    }
    if (!roomKey.isEmpty())
        m_currentRoomKey = roomKey;
}

bool NpcHud::shouldAutoDismissCard(const float playerPos[3], bool inCombat, bool modalUiOpen, float maxRangeFt) const
{
    QMutexLocker locker(&m_lock);
    if (!m_hasCard)
        return false;
    if (inCombat || modalUiOpen)
        return true;
    if (m_card.hasAnchor && finiteVec3(playerPos) && std::isfinite(maxRangeFt) && maxRangeFt > 0.f) {
        const float dx = playerPos[0] - m_card.anchorPos[0];
        const float dy = playerPos[1] - m_card.anchorPos[1];
        const float dz = playerPos[2] - m_card.anchorPos[2];
        if (dx * dx + dy * dy + dz * dz > maxRangeFt * maxRangeFt)
            return true;
    }
    return false;
}

bool NpcHud::checkAutoDismiss(const float playerPos[3], bool inCombat, bool modalUiOpen,
                              float maxRangeFt, uint32_t* outDismissedActor, QString* outOwnerMod)
{
    if (outDismissedActor)
        *outDismissedActor = 0u;
    if (outOwnerMod)
        outOwnerMod->clear();
    QMutexLocker locker(&m_lock);
    if (!m_hasCard)
        return false;
    bool dismiss = inCombat || modalUiOpen;
    if (!dismiss && m_card.hasAnchor && finiteVec3(playerPos) && std::isfinite(maxRangeFt) && maxRangeFt > 0.f) {
        const float dx = playerPos[0] - m_card.anchorPos[0];
        const float dy = playerPos[1] - m_card.anchorPos[1];
        const float dz = playerPos[2] - m_card.anchorPos[2];
        if (dx * dx + dy * dy + dz * dz > maxRangeFt * maxRangeFt)
            dismiss = true;
    }
    if (!dismiss)
        return false;
    if (outDismissedActor)
        *outDismissedActor = m_card.actorId;
    if (outOwnerMod)
        *outOwnerMod = m_card.modId;
    m_hasCard = false;
    m_card = {};
    return true;
}

float NpcHud::distanceFade(float distFt)
{
    if (!std::isfinite(distFt))
        return 0.f;
    if (distFt <= kBubbleFadeStartFt)
        return 1.f;
    if (distFt >= kBubbleMaxDistanceFt)
        return 0.f;
    const float span = kBubbleMaxDistanceFt - kBubbleFadeStartFt;
    return std::clamp(1.f - (distFt - kBubbleFadeStartFt) / span, 0.f, 1.f);
}

float NpcHud::timeFade(double nowSec, double expiresAt)
{
    if (!std::isfinite(nowSec) || !std::isfinite(expiresAt))
        return 0.f;
    const double left = expiresAt - nowSec;
    if (left <= 0.0)
        return 0.f;
    if (left >= double(kBubbleFadeTailS))
        return 1.f;
    return float(left / double(kBubbleFadeTailS));
}

const char* NpcHud::bubbleVertexShaderSource() { return kBubbleVS; }
const char* NpcHud::bubbleFragmentShaderSource() { return kBubbleFS; }
const char* NpcHud::hudVertexShaderSource() { return kHudVS; }
const char* NpcHud::hudFragmentShaderSource() { return kHudFS; }

void NpcHud::renderOverlay(const void* /*designerView*/, bool showHud)
{
    if (!showHud || m_glOff)
        return;

    QVector<BubbleEntry> bubbles;
    bool hasPrompt = false;
    PromptEntry prompt;
    bool hasCard = false;
    CardEntry card;
    bool hasCamera = false;
    double cameraVp[16] = {};
    float cameraEye[3] = {};
    double now = 0.0;
    {
        QMutexLocker locker(&m_lock);
        now = nowLocked();
        pruneExpiredLocked(now);
        for (const BubbleEntry& b : qAsConst(m_bubbles)) {
            if (showsInFrame(b.roomKey, m_currentRoomKey))
                bubbles.append(b);
        }
        prompt = m_prompt;
        const auto promptAnchors = m_anchors.constFind(prompt.modId);
        const QString promptFrame = promptAnchors != m_anchors.constEnd() ? promptAnchors->value(prompt.actorId).roomKey : QString();
        hasPrompt = m_hasPrompt && showsInFrame(promptFrame, m_currentRoomKey);
        hasCard = m_hasCard;
        card = m_card;
        hasCamera = m_hasCamera;
        if (hasCamera) {
            std::copy_n(m_cameraVp, 16, cameraVp);
            std::copy_n(m_cameraEye, 3, cameraEye);
        }
    }
    // Places from here on are from the eye: on a world they are too large for the graphics card's floats.
    for (BubbleEntry& b : bubbles) {
        for (int k = 0; k < 3; ++k)
            b.pos[k] = float(double(b.pos[k]) - double(cameraEye[k]));
    }
    for (int row = 0; row < 4; ++row)
        cameraVp[12 + row] += cameraVp[row] * double(cameraEye[0]) + cameraVp[4 + row] * double(cameraEye[1]) + cameraVp[8 + row] * double(cameraEye[2]);

    const bool drawBubbles = hasCamera && !bubbles.isEmpty();
    const bool drawPrompt = !hasCard && hasPrompt;
    const bool drawCard = hasCard;
    if (!drawBubbles && !drawPrompt && !drawCard)
        return;

    QOpenGLContext* const ctx = QOpenGLContext::currentContext();
    if (!ctx)
        return;

    if (!m_gl)
        m_gl = std::make_unique<GlState>();
    if (m_gl->context != ctx) {
        m_gl->destroyIfCurrent();
        if (!m_gl->gl.resolve(ctx)) {
            m_glOff = true;
            return;
        }
        m_gl->bubbleProg = compileProgram(m_gl->gl, kBubbleVS, kBubbleFS, {"a_at", "a_offset", "a_uv", "a_rgba"});
        m_gl->hudProg = compileProgram(m_gl->gl, kHudVS, kHudFS, {"a_px", "a_uv", "a_rgba"});
        if (!m_gl->bubbleProg || !m_gl->hudProg) {
            if (m_gl->bubbleProg) m_gl->gl.DeleteProgram(m_gl->bubbleProg);
            if (m_gl->hudProg) m_gl->gl.DeleteProgram(m_gl->hudProg);
            m_gl->resetHandlesOnly();
            m_glOff = true;
            return;
        }
        m_gl->context = ctx;
        m_gl->bubbleMvp = m_gl->gl.GetUniformLocation(m_gl->bubbleProg, "u_mvp");
        m_gl->bubbleViewport = m_gl->gl.GetUniformLocation(m_gl->bubbleProg, "u_viewport");
        m_gl->bubbleTex = m_gl->gl.GetUniformLocation(m_gl->bubbleProg, "u_tex");
        m_gl->bubbleMode = m_gl->gl.GetUniformLocation(m_gl->bubbleProg, "u_mode");
        m_gl->hudViewport = m_gl->gl.GetUniformLocation(m_gl->hudProg, "u_viewport");
        m_gl->hudTex = m_gl->gl.GetUniformLocation(m_gl->hudProg, "u_tex");
        m_gl->hudMode = m_gl->gl.GetUniformLocation(m_gl->hudProg, "u_mode");
        m_gl->gl.GenVertexArrays(1, &m_gl->vao);
        m_gl->gl.GenBuffers(1, &m_gl->vbo);
        m_gl->watch = std::make_shared<QObject>();
        QObject::connect(ctx, &QOpenGLContext::aboutToBeDestroyed, m_gl->watch.get(), [this, ctx] {
            if (m_gl && m_gl->context == ctx) {
                const std::shared_ptr<QObject> keepAlive = m_gl->watch;
                m_gl->resetHandlesOnly();
                (void)keepAlive;
            }
        }, Qt::DirectConnection);
    }

    GlState& s = *m_gl;
    const HudGlProcs& gl = s.gl;
    for (int i = 0; i < 16; ++i) {
        if (gl.GetError() == GL_NO_ERROR)
            break;
    }
    const KeptGl kept(gl);

    GLint vp[4] = {0, 0, 1, 1};
    gl.GetIntegerv(GL_VIEWPORT, vp);
    const float vw = float(std::max(1, vp[2]));
    const float vh = float(std::max(1, vp[3]));

    gl.Enable(GL_BLEND);
    gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.Disable(GL_CULL_FACE);
    gl.Disable(GL_POLYGON_OFFSET_FILL);
    gl.DepthMask(GL_FALSE);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindVertexArray(s.vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, s.vbo);

    // Build speech-bubble geometry first so glyph atlas contains every bubble + HUD character before upload.
    struct RenderedBubble
    {
        float distSq = 0.f;
        QVector<BubbleVertex> bg;
        QVector<BubbleVertex> glyphs;
    };
    QVector<RenderedBubble> renderedBubbles;
    if (drawBubbles) {
        constexpr float kFontPx = 13.f;
        constexpr float kLineH = 16.f;
        constexpr float kPadX = 10.f;
        constexpr float kPadY = 6.f;
        constexpr float kMaxW = 260.f;
        for (const BubbleEntry& b : qAsConst(bubbles)) {
            if (!b.hasPos)
                continue;
            const float distSq = b.pos[0] * b.pos[0] + b.pos[1] * b.pos[1] + b.pos[2] * b.pos[2];
            const float alpha = distanceFade(std::sqrt(distSq)) * timeFade(now, b.expiresAt);
            if (alpha <= 0.01f)
                continue;

            const QVector<QString> lines = wrapTextPx(b.text, kFontPx, false, kMaxW - kPadX * 2.f, 2, &s.letters);
            if (lines.isEmpty())
                continue;
            float maxLineW = 0.f;
            for (const QString& ln : lines)
                maxLineW = std::max(maxLineW, measureTextPx(ln, kFontPx, false, &s.letters));
            const float bw = maxLineW + kPadX * 2.f;
            const float bh = float(lines.size()) * kLineH + kPadY * 2.f;
            const float x0 = -bw * 0.5f;
            const float y1 = -18.f;
            const float y0 = y1 - bh;

            float bg[4], border[4], txt[4];
            bubbleColorsForStyle(b.style, bg, border, txt);
            scaleAlpha(bg, alpha);
            scaleAlpha(border, alpha);
            scaleAlpha(txt, alpha);

            RenderedBubble rb;
            rb.distSq = distSq;
            pushBubbleQuad(rb.bg, b.pos, x0, y0, x0 + bw, y0 + bh, 0.f, 0.f, 1.f, 1.f, bg);
            // Thin top/bottom/side border strips.
            pushBubbleQuad(rb.bg, b.pos, x0, y0, x0 + bw, y0 + 1.f, 0.f, 0.f, 1.f, 1.f, border);
            pushBubbleQuad(rb.bg, b.pos, x0, y1 - 1.f, x0 + bw, y1, 0.f, 0.f, 1.f, 1.f, border);
            pushBubbleQuad(rb.bg, b.pos, x0, y0 + 1.f, x0 + 1.f, y1 - 1.f, 0.f, 0.f, 1.f, 1.f, border);
            pushBubbleQuad(rb.bg, b.pos, x0 + bw - 1.f, y0 + 1.f, x0 + bw, y1 - 1.f, 0.f, 0.f, 1.f, 1.f, border);
            // Small tail triangle pointing toward the actor anchor.
            const BubbleVertex t0 = {{b.pos[0], b.pos[1], b.pos[2]}, {-6.f, y1}, {0.f, 0.f}, {bg[0], bg[1], bg[2], bg[3]}};
            const BubbleVertex t1 = {{b.pos[0], b.pos[1], b.pos[2]}, {6.f, y1}, {1.f, 0.f}, {bg[0], bg[1], bg[2], bg[3]}};
            const BubbleVertex t2 = {{b.pos[0], b.pos[1], b.pos[2]}, {0.f, y1 + 8.f}, {0.5f, 1.f}, {border[0], border[1], border[2], border[3]}};
            rb.bg << t0 << t1 << t2;

            for (int li = 0; li < lines.size(); ++li) {
                const float lineW = measureTextPx(lines[li], kFontPx, false, &s.letters);
                const float lx = -lineW * 0.5f;
                const float baseY = y0 + kPadY + float(li + 1) * kLineH - 3.f;
                pushBubbleText(rb.glyphs, b.pos, lines[li], lx, baseY, kFontPx, false, txt, &s.letters);
            }
            renderedBubbles.append(std::move(rb));
        }
        std::stable_sort(renderedBubbles.begin(), renderedBubbles.end(),
                         [](const RenderedBubble& a, const RenderedBubble& b) { return a.distSq > b.distSq; });
    }

    // Build 2D prompt / dialogue-card geometry.
    QVector<HudVertex> hudBg;
    QVector<HudVertex> hudGlyphs;
    if (drawPrompt) {
        const float bg[4] = {0.05f, 0.08f, 0.12f, 0.84f};
        const float border[4] = {0.32f, 0.78f, 0.90f, 0.86f};
        const float keyBg[4] = {0.14f, 0.34f, 0.44f, 0.92f};
        const float keyTxt[4] = {0.95f, 0.99f, 1.0f, 0.98f};
        const float labelTxt[4] = {0.92f, 0.96f, 0.99f, 0.96f};
        const float fontPx = 14.f;
        const float keyW = std::max(24.f, measureTextPx(prompt.keyLabel, fontPx, true, &s.letters) + 14.f);
        const float txtW = measureTextPx(prompt.text, fontPx, false, &s.letters);
        const float pw = keyW + txtW + 34.f;
        const float ph = 34.f;
        const float px = (vw - pw) * 0.5f;
        const float py = vh - 110.f;
        pushHudQuad(hudBg, px, py, px + pw, py + ph, 0.f, 0.f, 1.f, 1.f, bg);
        pushHudRectBorder(hudBg, px, py, pw, ph, 1.f, border);
        pushHudQuad(hudBg, px + 8.f, py + 6.f, px + 8.f + keyW, py + ph - 6.f, 0.f, 0.f, 1.f, 1.f, keyBg);
        const float keyTx = px + 8.f + (keyW - measureTextPx(prompt.keyLabel, fontPx, true, &s.letters)) * 0.5f;
        pushHudText(hudGlyphs, prompt.keyLabel, keyTx, py + 22.f, fontPx, true, keyTxt, &s.letters);
        pushHudText(hudGlyphs, prompt.text, px + 18.f + keyW, py + 22.f, fontPx, false, labelTxt, &s.letters);
    } else if (drawCard) {
        const float bg[4] = {0.05f, 0.08f, 0.12f, 0.88f};
        const float border[4] = {0.34f, 0.72f, 0.86f, 0.88f};
        const float accent[4] = {0.26f, 0.76f, 0.90f, 0.92f};
        const float divider[4] = {0.36f, 0.52f, 0.62f, 0.45f};
        const float speakerCol[4] = {0.96f, 0.98f, 1.0f, 0.99f};
        const float subCol[4] = {0.58f, 0.80f, 0.90f, 0.92f};
        const float bodyCol[4] = {0.90f, 0.93f, 0.96f, 0.96f};
        const float choiceKeyBg[4] = {0.14f, 0.30f, 0.40f, 0.88f};
        const float choiceCol[4] = {0.94f, 0.97f, 1.0f, 0.96f};
        const float hintCol[4] = {0.66f, 0.74f, 0.80f, 0.80f};

        const float cw = std::min(680.f, std::max(260.f, vw - 48.f));
        const float padX = 20.f;
        const float innerW = cw - padX * 2.f;
        const QVector<QString> bodyLines = wrapTextPx(card.body, 14.f, false, innerW, 6, &s.letters);
        const float headerH = card.subtitle.isEmpty() ? 38.f : 56.f;
        const float bodyH = float(std::max(1, bodyLines.size())) * 20.f + 10.f;
        const float choicesH = float(card.choiceCount) * 26.f + (card.choiceCount > 0 ? 12.f : 0.f);
        const float footerH = 24.f;
        const float ch = 12.f + headerH + bodyH + 10.f + choicesH + footerH;
        const float cx = (vw - cw) * 0.5f;
        const float cy = std::max(20.f, vh - ch - 44.f);

        pushHudQuad(hudBg, cx, cy, cx + cw, cy + ch, 0.f, 0.f, 1.f, 1.f, bg);
        pushHudRectBorder(hudBg, cx, cy, cw, ch, 1.f, border);
        pushHudQuad(hudBg, cx, cy, cx + cw, cy + 3.f, 0.f, 0.f, 1.f, 1.f, accent);

        float curY = cy + 28.f;
        if (!card.speaker.isEmpty())
            pushHudText(hudGlyphs, card.speaker, cx + padX, curY, 18.f, true, speakerCol, &s.letters);
        if (!card.subtitle.isEmpty()) {
            curY += 18.f;
            pushHudText(hudGlyphs, card.subtitle, cx + padX, curY, 12.f, false, subCol, &s.letters);
        }
        curY += 22.f;
        for (const QString& ln : bodyLines) {
            pushHudText(hudGlyphs, ln, cx + padX, curY, 14.f, false, bodyCol, &s.letters);
            curY += 20.f;
        }
        curY += 2.f;
        pushHudQuad(hudBg, cx + padX, curY, cx + cw - padX, curY + 1.f, 0.f, 0.f, 1.f, 1.f, divider);
        curY += 12.f;
        for (uint32_t i = 0; i < card.choiceCount; ++i) {
            const QString keyTxt = QString::number(i + 1u);
            pushHudQuad(hudBg, cx + padX, curY - 4.f, cx + padX + 20.f, curY + 16.f, 0.f, 0.f, 1.f, 1.f, choiceKeyBg);
            pushHudText(hudGlyphs, keyTxt, cx + padX + 6.f, curY + 11.f, 13.f, true, speakerCol, &s.letters);
            pushHudText(hudGlyphs, card.choices[i], cx + padX + 30.f, curY + 11.f, 14.f, false, choiceCol, &s.letters);
            curY += 26.f;
        }
        const QString hint = card.choiceCount > 0 ? QStringLiteral("1-%1 Choose    Esc Close").arg(card.choiceCount)
                                                  : QStringLiteral("Esc Close");
        pushHudText(hudGlyphs, hint, cx + padX, cy + ch - 10.f, 11.f, false, hintCol, &s.letters);
    }

    if (!s.letters.sheet().isNull() && s.letters.changed() != s.letterRev) {
        if (!s.letterTex)
            gl.GenTextures(1, &s.letterTex);
        uploadAtlas(gl, s.letters.sheet(), s.letterTex);
        s.letterRev = s.letters.changed();
    }

    // Pass 1: 3D depth-tested distance-faded speech bubbles, sorted far-to-near (background + glyphs per bubble).
    if (!renderedBubbles.isEmpty()) {
        float mvpF[16];
        for (int i = 0; i < 16; ++i)
            mvpF[i] = float(cameraVp[i]);
        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(GL_LEQUAL);
        gl.UseProgram(s.bubbleProg);
        gl.UniformMatrix4fv(s.bubbleMvp, 1, GL_FALSE, mvpF);
        gl.Uniform2f(s.bubbleViewport, vw, vh);
        gl.Uniform1i(s.bubbleTex, 0);
        gl.EnableVertexAttribArray(0);
        gl.EnableVertexAttribArray(1);
        gl.EnableVertexAttribArray(2);
        gl.EnableVertexAttribArray(3);
        gl.DisableVertexAttribArray(4);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BubbleVertex), reinterpret_cast<const void*>(offsetof(BubbleVertex, at)));
        gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BubbleVertex), reinterpret_cast<const void*>(offsetof(BubbleVertex, offset)));
        gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(BubbleVertex), reinterpret_cast<const void*>(offsetof(BubbleVertex, uv)));
        gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(BubbleVertex), reinterpret_cast<const void*>(offsetof(BubbleVertex, rgba)));
        for (const RenderedBubble& rb : qAsConst(renderedBubbles)) {
            if (!rb.bg.isEmpty()) {
                gl.Uniform1i(s.bubbleMode, 0);
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(rb.bg.size()) * GLsizeiptr(sizeof(BubbleVertex)), rb.bg.constData(), GL_STREAM_DRAW);
                gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(rb.bg.size()));
            }
            if (!rb.glyphs.isEmpty() && s.letterTex) {
                gl.BindTexture(GL_TEXTURE_2D, s.letterTex);
                gl.Uniform1i(s.bubbleMode, 1);
                gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(rb.glyphs.size()) * GLsizeiptr(sizeof(BubbleVertex)), rb.glyphs.constData(), GL_STREAM_DRAW);
                gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(rb.glyphs.size()));
            }
        }
    }

    // Pass 2: 2D non-pausing interact prompt / dialogue card overlay.
    if (!hudBg.isEmpty() || (!hudGlyphs.isEmpty() && s.letterTex)) {
        gl.Disable(GL_DEPTH_TEST);
        gl.UseProgram(s.hudProg);
        gl.Uniform2f(s.hudViewport, vw, vh);
        gl.Uniform1i(s.hudTex, 0);
        gl.EnableVertexAttribArray(0);
        gl.EnableVertexAttribArray(1);
        gl.EnableVertexAttribArray(2);
        gl.DisableVertexAttribArray(3);
        gl.DisableVertexAttribArray(4);
        gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(offsetof(HudVertex, px)));
        gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(offsetof(HudVertex, uv)));
        gl.VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(HudVertex), reinterpret_cast<const void*>(offsetof(HudVertex, rgba)));
        if (!hudBg.isEmpty()) {
            gl.Uniform1i(s.hudMode, 0);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(hudBg.size()) * GLsizeiptr(sizeof(HudVertex)), hudBg.constData(), GL_STREAM_DRAW);
            gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(hudBg.size()));
        }
        if (!hudGlyphs.isEmpty() && s.letterTex) {
            gl.BindTexture(GL_TEXTURE_2D, s.letterTex);
            gl.Uniform1i(s.hudMode, 1);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(hudGlyphs.size()) * GLsizeiptr(sizeof(HudVertex)), hudGlyphs.constData(), GL_STREAM_DRAW);
            gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(hudGlyphs.size()));
        }
    }

    if (gl.GetError() != GL_NO_ERROR)
        m_glOff = true;
}

} // namespace draw
